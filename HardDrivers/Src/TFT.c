#include "main.h"
#include "SPI.h"
#include "TFT.h"
#include "TFT_Font.h"

/**
 ******************************************************************************
 * @file    TFT.c
 * @brief   ST7789 240x320 SPI TFT 驱动（STM32 HAL 库版本）
 * @details
 *   本文件实现 ST7789 控制器的完整驱动：
 *     - 控制线 CS / DC / RST 用普通 GPIO 软件翻转；
 *     - 像素数据通过 SPI1 硬件外设发送（8 位、MSB 先发、18MHz）；
 *     - 颜色格式为 RGB565（16 位/像素，高字节先发）。
 *
 *   接线（与 CubeMX 配置一致）：
 *     1 GND  -> GND
 *     2 VCC  -> 3.3V
 *     3 SCK  -> PA5  (SPI1_SCK)
 *     4 SDA  -> PA7  (SPI1_MOSI)
 *     5 RST  -> PA4  (GPIO 推挽输出)
 *     6 DC   -> PA8  (GPIO 推挽输出)
 *     7 CS   -> PB5  (GPIO 推挽输出)
 *
 *   依赖：
 *     - MX_SPI1_Init()：CubeMX 生成的 SPI1 初始化，必须先于 TFT_Init() 执行；
 *     - SPI_WriteByte() / SPI_WriteBuff()：SPI.c 中的阻塞式发送封装；
 *     - OLED_F8x16[][16]：TFT_Font.h 中的 8x16 ASCII 点阵字库。
 *
 *   典型使用顺序：
 *     @code
 *     MX_SPI1_Init();          // 1. 初始化 SPI 外设
 *     TFT_Init();              // 2. 复位并配置屏幕（内部会清屏为黑色）
 *     TFT_SetRotation(0);      // 3. 可选：设置显示方向
 *     TFT_ShowString(...);     // 4. 调用各绘图 / 文字接口
 *     @endcode
 *
 *   注意（RTOS / 中断环境）：
 *     - 本驱动不是线程安全的：内部共用静态缓冲区 s_pix_buf、静态宽高变量
 *       tft_width / tft_height 以及外设句柄 hspi1。多任务同时绘图会花屏，
 *       应保证同一时刻只有一个任务调用本文件中的接口（或在外层加互斥量）。
 *     - 所有函数都是阻塞式的，且 TFT_Init() 内部使用 HAL_Delay()，
 *       因此不能在中断服务函数中调用（HAL_Delay 依赖 SysTick 计数）。
 *     - 全屏刷新需要发送 153600 字节，18MHz 下约几十毫秒，期间 CPU 忙等。
 *     - 后续若追求更高刷屏速度，可把 SPI_WriteBuff 改成 DMA 版本。
 ******************************************************************************
 */

/* ------------------------- 片选 / 数据命令控制宏 ------------------------- */

/**
 * @defgroup TFT_CTRL_PINS TFT 控制引脚宏
 * @brief    用宏封装 HAL_GPIO_WritePin，避免在代码里重复写端口和引脚名。
 * @{
 */
/* CS（片选）：低电平选中 TFT，高电平释放总线 */
#define TFT_CS_LOW()    HAL_GPIO_WritePin(TFT_CS_GPIO_Port,  TFT_CS_Pin,  GPIO_PIN_RESET)
#define TFT_CS_HIGH()   HAL_GPIO_WritePin(TFT_CS_GPIO_Port,  TFT_CS_Pin,  GPIO_PIN_SET)
/* DC（数据/命令选择）：低电平表示命令，高电平表示数据 */
#define TFT_DC_CMD()    HAL_GPIO_WritePin(TFT_DC_GPIO_Port,  TFT_DC_Pin,  GPIO_PIN_RESET)
#define TFT_DC_DATA()   HAL_GPIO_WritePin(TFT_DC_GPIO_Port,  TFT_DC_Pin,  GPIO_PIN_SET)
/* RST（复位）：低电平复位，高电平正常工作 */
#define TFT_RST_LOW()   HAL_GPIO_WritePin(TFT_RST_GPIO_Port, TFT_RST_Pin, GPIO_PIN_RESET)
#define TFT_RST_HIGH()  HAL_GPIO_WritePin(TFT_RST_GPIO_Port, TFT_RST_Pin, GPIO_PIN_SET)
/** @} */

/**
 * @brief MADCTL（0x36）寄存器中的 BGR 位。
 * @details
 *   ST7789 内部按 BGR 顺序驱动像素，但不同批次面板的 RGB/BGR 顺序可能不同。
 *   - 0x00：不置 BGR 位，颜色顺序为 RGB（多数模块用这个）；
 *   - 0x08：置 BGR 位，颜色顺序为 BGR。
 *   如果发现红色和蓝色反了（例如红色显示成蓝色），把它改成 0x08 即可。
 */
#define TFT_MADCTL_BGR      0x00

/**
 * @brief 是否在初始化时打开反显（INVON，0x21）。
 * @details
 *   部分 IPS 屏的默认极性相反，表现为黑白颠倒（黑色变白、白色变黑）。
 *   把该宏改成 1，TFT_Init() 会额外发送一条 INVON 命令修正显示。
 */
#define TFT_USE_INVERSION   0

/* ------------------------- 内部变量 ------------------------- */

/*
 * 当前屏幕的逻辑宽高（像素）。
 * 初始为竖屏 240x320，调用 TFT_SetRotation() 后会在 240x320 与 320x240
 * 之间切换；所有绘图接口的越界判断和窗口计算都依赖这两个变量。
 *
 * 注意：这是文件内部的静态变量，多任务并发读写时可能读到“半个”新值，
 *       因此旋转操作应在没有其它任务绘图时进行。
 */
static uint16_t tft_width  = TFT_WIDTH;
static uint16_t tft_height = TFT_HEIGHT;

/*
 * 复用缓冲区：用于把一行像素（RGB565，每像素 2 字节）打包成 SPI 发送格式。
 * 一行最多 TFT_MAX_WIDTH = 320 个像素，所以需要 320 * 2 = 640 字节。
 *
 * 作用：
 *   - TFT_FillRect() 先往这里填满同一种颜色，再反复发送，避免重复计算；
 *   - TFT_ShowPicture() 逐行把 16 位颜色拆成“高字节、低字节”后发送。
 * 占用的是静态 RAM（不占 FreeRTOS 堆），但它被所有绘图函数共用，
 * 所以本驱动不是可重入的。
 */
static uint8_t s_pix_buf[TFT_MAX_WIDTH * 2];

/* ------------------------- 基础读写函数 ------------------------- */
/*
 * ST7789 的通信时序：
 *   1. CS 拉低选中屏幕；
 *   2. DC 为低 -> 随后的字节是“命令”，DC 为高 -> 随后的字节是“数据”；
 *   3. 发送命令后紧跟着发送该命令的参数（数据），屏幕在 CS 拉高后生效。
 * 下面三个函数就是这套时序的最小封装。
 */

/**
 * @brief  向 TFT 写一条命令
 * @param  cmd ST7789 命令码（例如 0x01=软复位、0x2A=列地址、0x2C=写显存）
 * @retval 无
 * @note   函数内部自动完成 CS 选中/释放，DC 固定为“命令”电平。
 *         一次只发送 1 字节，命令参数需另用 TFT_WriteData8/TFT_WriteDataBuff 发送。
 */
static void TFT_WriteCmd(uint8_t cmd)
{
    TFT_CS_LOW();       /* 选中屏幕 */
    TFT_DC_CMD();       /* DC=0，表示接下来是命令 */
    SPI_WriteByte(cmd);
    TFT_CS_HIGH();      /* 释放屏幕 */
}

/**
 * @brief  向 TFT 写一个数据字节
 * @param  data 数据字节（命令参数）
 * @retval 无
 * @note   用于只有一个参数的短命令，例如 COLMOD(0x3A) 的参数 0x55。
 *         多个参数的场合请用 TFT_WriteDataBuff()，可减少 CS 翻转次数。
 */
static void TFT_WriteData8(uint8_t data)
{
    TFT_CS_LOW();
    TFT_DC_DATA();      /* DC=1，表示接下来是数据 */
    SPI_WriteByte(data);
    TFT_CS_HIGH();
}

/**
 * @brief  向 TFT 连续写多个数据字节
 * @param  buf 数据缓冲区首地址（不可为 NULL，SPI.c 内部会做检查）
 * @param  len 要发送的字节数，1 ~ 65535
 * @retval 无
 * @note   len 受 HAL_SPI_Transmit() 的 uint16_t 长度参数限制，本驱动内部
 *         每次最多发送 640 字节，远小于该上限。
 */
static void TFT_WriteDataBuff(const uint8_t *buf, uint16_t len)
{
    TFT_CS_LOW();
    TFT_DC_DATA();
    SPI_WriteBuff(buf, len);
    TFT_CS_HIGH();
}

/**
 * @brief  设置显示窗口（ST7789 的 CASET / RASET / RAMWR）
 * @param  x1 窗口左上角列坐标（0 ~ tft_width-1，包含）
 * @param  y1 窗口左上角行坐标（0 ~ tft_height-1，包含）
 * @param  x2 窗口右下角列坐标（>= x1，包含）
 * @param  y2 窗口右下角行坐标（>= y1，包含）
 * @retval 无
 * @pre    调用者需保证 x1<=x2、y1<=y2 且坐标在屏幕范围内，
 *         否则会向屏幕写入非法窗口而花屏（各公开接口内部已做裁剪/检查）。
 * @note   设置窗口后，连续写入的颜色数据会自动按窗口从左到右、从上到下
 *         顺序填充；窗口状态会一直保持，直到再次执行本函数或发送新命令。
 *         所以每次开始一块新的区域绘制前都要重新调用本函数。
 */
static void TFT_SetWindow(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint8_t buf[4];

    /*
     * 0x2A：列地址范围（CASET）
     * 参数为 4 字节，格式：XSH(高字节)、XSL(低字节)、XEH、XEL，
     * 即起始列和结束列各用一个 16 位数表示，且必须是“高字节先发”。
     */
    TFT_WriteCmd(0x2A);
    buf[0] = (uint8_t)(x1 >> 8);            /* 起始列高 8 位 */
    buf[1] = (uint8_t)(x1 & 0xFF);          /* 起始列低 8 位 */
    buf[2] = (uint8_t)(x2 >> 8);            /* 结束列高 8 位 */
    buf[3] = (uint8_t)(x2 & 0xFF);          /* 结束列低 8 位 */
    TFT_WriteDataBuff(buf, 4);

    /*
     * 0x2B：行地址范围（RASET）
     * 参数格式与 CASET 相同：YSH、YSL、YEH、YEL。
     */
    TFT_WriteCmd(0x2B);
    buf[0] = (uint8_t)(y1 >> 8);            /* 起始行高 8 位 */
    buf[1] = (uint8_t)(y1 & 0xFF);          /* 起始行低 8 位 */
    buf[2] = (uint8_t)(y2 >> 8);            /* 结束行高 8 位 */
    buf[3] = (uint8_t)(y2 & 0xFF);          /* 结束行低 8 位 */
    TFT_WriteDataBuff(buf, 4);

    /*
     * 0x2C：开始写显存（RAMWR）
     * 之后发送的每个 16 位数据都会被填到窗口中“当前光标”的位置，
     * 光标自动右移/换行，直到窗口填满后又回到窗口起点。
     */
    TFT_WriteCmd(0x2C);
}

/* ------------------------- 初始化 ------------------------- */

/**
 * @brief  TFT 初始化
 * @retval 无
 * @pre    调用之前必须已经执行 MX_SPI1_Init()，并且 RST/DC/CS 引脚
 *         已配置为推挽输出（MX_GPIO_Init() 中完成）。
 * @note   初始化流程：硬件复位 -> 软件复位 -> 退出睡眠 -> 设置像素格式
 *         -> 设置方向 -> porch/电压/帧率/Gamma 等参数 -> 开显示 -> 清屏。
 * @note   全部延时都用 HAL_Delay()（忙等），合计约 500ms，建议在
 *         main() 中、osKernelStart() 之前调用；若必须在任务中调用，
 *         请把 HAL_Delay 换成 osDelay/vTaskDelay 以让出 CPU。
 * @warning 不能在中断中调用（HAL_Delay 依赖 SysTick，SPI 为阻塞发送）。
 */
void TFT_Init(void)
{
    /* 1. 硬件复位：RST 拉低至少 10ms，再拉高等待 120ms */
    TFT_CS_HIGH();          /* 复位期间先释放片选，避免误接收命令 */
    TFT_RST_LOW();
    HAL_Delay(20);          /* 低电平保持 20ms > 手册要求的 10ms */
    TFT_RST_HIGH();
    HAL_Delay(120);         /* 等待内部电源稳定、寄存器恢复默认值 */

    /* 2. 软件复位：把控制器内部寄存器恢复为默认状态 */
    TFT_WriteCmd(0x01);         /* SWRESET */
    HAL_Delay(120);             /* 软复位后需等待 >= 120ms 才能发下一条命令 */

    /* 3. 退出睡眠模式，打开内部振荡器和电荷泵 */
    TFT_WriteCmd(0x11);         /* SLPOUT */
    HAL_Delay(120);             /* 手册要求等待 120ms */

    /* 4. 像素格式：16 位 RGB565（每个像素 2 字节，高字节先发） */
    TFT_WriteCmd(0x3A);         /* COLMOD */
    TFT_WriteData8(0x55);       /* 0x55 = 16bit/pixel，RGB565 */

    /* 5. 显示方向（后面 TFT_SetRotation 会重新设置一次） */
    TFT_SetRotation(0);         /* 默认竖屏 240x320 */

    /* 6. porch 设置（前后沿）：决定行/场消隐时间，一般用厂商推荐值 */
    TFT_WriteCmd(0xB2);         /* PORCTRL */
    TFT_WriteData8(0x0C);       /* 后沿 */
    TFT_WriteData8(0x0C);       /* 前沿 */
    TFT_WriteData8(0x00);       /* 分离消隐 */
    TFT_WriteData8(0x33);       /* 行消隐 */
    TFT_WriteData8(0x33);       /* 场消隐 */

    /* 7. 栅极电压控制（VGH/VGL） */
    TFT_WriteCmd(0xB7);         /* GCTRL */
    TFT_WriteData8(0x35);       /* VGH=13.2V，VGL=-10.4V 左右 */

    /* 8. VCOM 电压 */
    TFT_WriteCmd(0xBB);         /* VCOMS */
    TFT_WriteData8(0x19);       /* VCOM = 0.9V */

    /* 9. LCM 控制：设置 X 方向电压幅度等 */
    TFT_WriteCmd(0xC0);         /* LCMCTRL */
    TFT_WriteData8(0x2C);

    /* 10. VDV 与 VRH 命令使能：允许后面的 0xC3/0xC4 生效 */
    TFT_WriteCmd(0xC2);         /* VDVVRHEN */
    TFT_WriteData8(0x01);       /* 0x01 = 命令使能 */

    /* 11. VRH 设置：VGH 与 VGL 之间的电压基准 */
    TFT_WriteCmd(0xC3);         /* VRHS */
    TFT_WriteData8(0x12);

    /* 12. VDV 设置：源极驱动电压幅度 */
    TFT_WriteCmd(0xC4);         /* VDVS */
    TFT_WriteData8(0x20);

    /* 13. 帧率控制：60Hz 左右 */
    TFT_WriteCmd(0xC6);         /* FRCTRL2 */
    TFT_WriteData8(0x0F);       /* 0x0F 对应约 60Hz */

    /* 14. 电源控制：电荷泵和升压电路的工作参数 */
    TFT_WriteCmd(0xD0);         /* PWCTRL1 */
    TFT_WriteData8(0xA4);
    TFT_WriteData8(0xA1);

    /* 15. 正极性 Gamma 校正（14 个参数，影响灰阶线性度/色彩） */
    TFT_WriteCmd(0xE0);         /* PVGAMCTRL */
    TFT_WriteData8(0xD0);
    TFT_WriteData8(0x04);
    TFT_WriteData8(0x0D);
    TFT_WriteData8(0x11);
    TFT_WriteData8(0x13);
    TFT_WriteData8(0x2B);
    TFT_WriteData8(0x3F);
    TFT_WriteData8(0x54);
    TFT_WriteData8(0x4C);
    TFT_WriteData8(0x18);
    TFT_WriteData8(0x0D);
    TFT_WriteData8(0x0B);
    TFT_WriteData8(0x1F);
    TFT_WriteData8(0x23);

    /* 16. 负极性 Gamma 校正（14 个参数，与正极性成对使用） */
    TFT_WriteCmd(0xE1);         /* NVGAMCTRL */
    TFT_WriteData8(0xD0);
    TFT_WriteData8(0x04);
    TFT_WriteData8(0x0C);
    TFT_WriteData8(0x11);
    TFT_WriteData8(0x13);
    TFT_WriteData8(0x2C);
    TFT_WriteData8(0x3F);
    TFT_WriteData8(0x44);
    TFT_WriteData8(0x51);
    TFT_WriteData8(0x2F);
    TFT_WriteData8(0x1F);
    TFT_WriteData8(0x1F);
    TFT_WriteData8(0x20);
    TFT_WriteData8(0x23);

#if TFT_USE_INVERSION
    /* 17. 打开反显（部分 IPS 屏需要，宏 TFT_USE_INVERSION 为 1 时生效） */
    TFT_WriteCmd(0x21);         /* INVON */
#endif

    /* 18. 打开显示，屏幕开始输出画面 */
    TFT_WriteCmd(0x29);         /* DISPON */
    HAL_Delay(20);              /* 等待显示稳定 */

    /* 19. 清屏为黑色（内部会先设置全屏窗口，再连续写入 0x0000） */
    TFT_Fill(TFT_BLACK);
}

/**
 * @brief  设置屏幕旋转方向
 * @param  rotation 方向编号，取值为 0/1/2/3，其它值会自动按 & 0x03 取模：
 *                  - 0：竖屏        240x320（正常方向）
 *                  - 1：横屏        320x240（顺时针旋转 90°）
 *                  - 2：竖屏翻转    240x320（旋转 180°）
 *                  - 3：横屏翻转    320x240（逆时针旋转 90°）
 * @retval 无
 * @note   函数会同时更新内部的 tft_width / tft_height，使后续绘图
 *         使用新的坐标系；切换方向后屏幕原有内容不会重排。
 * @warning 多任务环境下不要在其它任务正在绘图时切换方向，
 *          否则本次绘制的窗口可能按旧宽高计算而花屏。
 */
void TFT_SetRotation(uint8_t rotation)
{
    /*
     * MADCTL(0x36) 位定义：
     *   MY (0x80)：行地址顺序，1 = 从下到上
     *   MX (0x40)：列地址顺序，1 = 从右到左
     *   MV (0x20)：行列交换，1 = 横屏（宽高互换）
     *   BGR(0x08)：红蓝顺序，1 = BGR（见 TFT_MADCTL_BGR 说明）
     *
     * 本数组给出 4 个方向的基础值，实际发送时再或上 BGR 位：
     *   0: 0x00 -> MY=0 MX=0 MV=0  竖屏      240x320
     *   1: 0x60 -> MY=0 MX=1 MV=1  横屏      320x240
     *   2: 0xC0 -> MY=1 MX=1 MV=0  竖屏翻转  240x320
     *   3: 0xA0 -> MY=1 MX=0 MV=1  横屏翻转  320x240
     */
    static const uint8_t madctl[4] = {0x00, 0x60, 0xC0, 0xA0};

    rotation &= 0x03;                           /* 限制在 0~3，防止数组越界 */

    TFT_WriteCmd(0x36);                         /* MADCTL */
    TFT_WriteData8(madctl[rotation] | TFT_MADCTL_BGR);

    if (rotation & 0x01)
    {
        /* 1、3 为横屏：宽高互换 */
        tft_width  = TFT_HEIGHT;                /* 320 */
        tft_height = TFT_WIDTH;                 /* 240 */
    }
    else
    {
        /* 0、2 为竖屏：使用原始宽高 */
        tft_width  = TFT_WIDTH;                 /* 240 */
        tft_height = TFT_HEIGHT;                /* 320 */
    }
}

/**
 * @brief  获取当前屏幕宽度
 * @return 当前方向下的宽度（竖屏 240，横屏 320）
 * @note   返回值会随 TFT_SetRotation() 改变，可用于居中计算。
 */
uint16_t TFT_GetWidth(void)
{
    return tft_width;
}

/**
 * @brief  获取当前屏幕高度
 * @return 当前方向下的高度（竖屏 320，横屏 240）
 * @note   返回值会随 TFT_SetRotation() 改变，可用于底部对齐计算。
 */
uint16_t TFT_GetHeight(void)
{
    return tft_height;
}

/* ------------------------- 绘图函数 ------------------------- */
/*
 * 所有绘图接口的坐标原点 (0,0) 在屏幕左上角，x 向右增大，y 向下增大；
 * 颜色一律为 RGB565（0xRRGGBB 压缩成 16 位），可参考 TFT.h 中的颜色宏。
 * 除 TFT_DrawLine / TFT_DrawCircle 使用有符号坐标外，其余接口为无符号。
 */

/**
 * @brief  整屏填充
 * @param  color 填充颜色（RGB565，例如 TFT_BLACK / TFT_WHITE）
 * @retval 无
 * @note   等价于 TFT_FillRect(0, 0, tft_width, tft_height, color)。
 * @note   耗时 ≈ 宽 * 高 * 2 字节 / SPI 速率。240x320 在 18MHz 下约 70ms，
 *         属于阻塞操作，请勿在要求实时响应的循环中频繁调用。
 */
void TFT_Fill(uint16_t color)
{
    TFT_FillRect(0, 0, tft_width, tft_height, color);
}

/**
 * @brief  填充矩形
 * @param  x     矩形左上角 x 坐标（列，0 ~ tft_width-1）
 * @param  y     矩形左上角 y 坐标（行，0 ~ tft_height-1）
 * @param  w     矩形宽度（像素），0 表示不绘制
 * @param  h     矩形高度（像素），0 表示不绘制
 * @param  color 填充颜色（RGB565）
 * @retval 无
 * @note   自动裁剪：当矩形超出屏幕右边界或下边界时，只绘制屏幕内可见部分；
 *         当左上角已经在屏幕外时直接返回。
 * @note   实现方式：设置一次窗口后，把同一种颜色打包进 s_pix_buf，
 *         每次最多发送“一行”的数据量（640 字节），循环直到填满。
 * @warning 使用了共享缓冲区 s_pix_buf，多任务同时调用会互相覆盖数据。
 */
void TFT_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    uint32_t total;         /* 需要发送的总像素个数 = w * h */
    uint16_t i;             /* 填充缓冲区时的循环变量 */
    uint16_t chunk;         /* 每次最多发送的像素个数（一行） */

    /* 参数检查与裁剪：超出屏幕的部分直接裁掉 */
    if (w == 0 || h == 0)
    {
        return;                             /* 宽或高为 0，无需绘制 */
    }
    if (x >= tft_width || y >= tft_height)
    {
        return;                             /* 左上角已在屏幕外，整块不可见 */
    }
    if ((uint32_t)x + w > tft_width)
    {
        w = tft_width - x;                  /* 右边界超限：裁掉右侧 */
    }
    if ((uint32_t)y + h > tft_height)
    {
        h = tft_height - y;                 /* 下边界超限：裁掉底部 */
    }

    /* 设置窗口：x2/y2 为包含式坐标，所以要减 1 */
    TFT_SetWindow(x, y, (uint16_t)(x + w - 1), (uint16_t)(y + h - 1));

    /* 一次最多打包 tft_width 个像素（不超过复用缓冲区容量 640 字节） */
    chunk = tft_width;

    /* 先把缓冲区填满同一种颜色（大端序：高字节在前，与 RGB565 传输顺序一致） */
    for (i = 0; i < chunk; i++)
    {
        s_pix_buf[i * 2]     = (uint8_t)(color >> 8);      /* 高字节 RRRRRGGG */
        s_pix_buf[i * 2 + 1] = (uint8_t)(color & 0xFF);    /* 低字节 GGGBBBBB */
    }

    total = (uint32_t)w * h;                /* 用 32 位避免 240*320 溢出 uint16_t */

    /* 连续写入所有像素：CS 只拉低一次，中间不释放，效率最高 */
    TFT_CS_LOW();
    TFT_DC_DATA();
    while (total > 0)
    {
        /* 本次发送 n 个像素（最后一轮可能不足一块） */
        uint16_t n = (total > chunk) ? chunk : (uint16_t)total;
        SPI_WriteBuff(s_pix_buf, (uint16_t)(n * 2));       /* 每个像素 2 字节 */
        total -= n;
    }
    TFT_CS_HIGH();
}

/**
 * @brief  画一个像素点
 * @param  x     像素列坐标（0 ~ tft_width-1）
 * @param  y     像素行坐标（0 ~ tft_height-1）
 * @param  color 像素颜色（RGB565）
 * @retval 无
 * @note   坐标越界时直接返回，不产生任何操作。
 * @note   每个点都需要“设置窗口 + 发送 2 字节”，开销较大；
 *         画线、画圆内部会大量调用它，批量绘图时优先使用 TFT_FillRect。
 * @warning 不要在中断中调用（内部会访问 SPI 外设并阻塞等待发送完成）。
 */
void TFT_DrawPoint(uint16_t x, uint16_t y, uint16_t color)
{
    uint8_t buf[2];         /* 一个像素的大端字节序数据：buf[0]=高字节, buf[1]=低字节 */

    if (x >= tft_width || y >= tft_height)
    {
        return;                             /* 越界点直接丢弃 */
    }

    TFT_SetWindow(x, y, x, y);              /* 把显示窗口缩小到 1x1，即该点 */

    buf[0] = (uint8_t)(color >> 8);         /* 高字节 */
    buf[1] = (uint8_t)(color & 0xFF);       /* 低字节 */

    TFT_CS_LOW();
    TFT_DC_DATA();
    SPI_WriteBuff(buf, 2);
    TFT_CS_HIGH();
}

/**
 * @brief  画直线（Bresenham 算法，支持任意方向）
 * @param  x1    起点 x 坐标（可为负，超出屏幕的部分自动丢弃）
 * @param  y1    起点 y 坐标
 * @param  x2    终点 x 坐标
 * @param  y2    终点 y 坐标
 * @param  color 线条颜色（RGB565）
 * @retval 无
 * @note   水平线和垂直线会走 TFT_FillRect 快速路径，速度远快于逐点绘制。
 * @note   Bresenham 算法只使用整数加法和比较，不需要浮点运算，
 *         非常适合没有 FPU 的 Cortex-M3；误差项 err 决定下一步沿 x 还是 y 前进。
 */
void TFT_DrawLine(int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t color)
{
    int16_t dx, dy;         /* 起终点在 x/y 方向的距离绝对值 */
    int16_t sx, sy;         /* x/y 方向的步进方向：+1 或 -1 */
    int16_t err, e2;        /* 误差项及其两倍值，用于决定像素行进方向 */

    /* 水平线、垂直线直接用 FillRect，速度快很多 */
    if (y1 == y2)
    {
        if (x1 > x2) { int16_t t = x1; x1 = x2; x2 = t; }   /* 保证 x1 <= x2 */
        TFT_FillRect((uint16_t)x1, (uint16_t)y1,
                     (uint16_t)(x2 - x1 + 1), 1, color);    /* 宽度 = 点数 */
        return;
    }
    if (x1 == x2)
    {
        if (y1 > y2) { int16_t t = y1; y1 = y2; y2 = t; }   /* 保证 y1 <= y2 */
        TFT_FillRect((uint16_t)x1, (uint16_t)y1,
                     1, (uint16_t)(y2 - y1 + 1), color);    /* 高度 = 点数 */
        return;
    }

    dx = (x1 < x2) ? (x2 - x1) : (x1 - x2);     /* |Δx| */
    dy = (y1 < y2) ? (y2 - y1) : (y1 - y2);     /* |Δy| */
    sx = (x1 < x2) ? 1 : -1;                    /* 每步 x 的增量方向 */
    sy = (y1 < y2) ? 1 : -1;                    /* 每步 y 的增量方向 */
    err = dx - dy;                              /* 误差初值，衡量当前偏离理想直线的程度 */

    while (1)
    {
        /* 画当前点（越界点由 TFT_DrawPoint 内部丢弃） */
        TFT_DrawPoint((uint16_t)x1, (uint16_t)y1, color);

        if (x1 == x2 && y1 == y2)
        {
            break;                              /* 到达终点，结束 */
        }

        e2 = err * 2;                           /* 用两倍误差避免浮点/除法 */
        if (e2 > -dy)
        {
            err -= dy;                          /* 本步向 x 方向推进 */
            x1 += sx;
        }
        if (e2 < dx)
        {
            err += dx;                          /* 本步向 y 方向推进 */
            y1 += sy;
        }
    }
}

/**
 * @brief  画矩形边框（空心矩形）
 * @param  x     左上角 x 坐标
 * @param  y     左上角 y 坐标
 * @param  w     矩形宽度（像素），0 表示不绘制
 * @param  h     矩形高度（像素），0 表示不绘制
 * @param  color 边框颜色（RGB565）
 * @retval 无
 * @note   由 4 条 1 像素宽的实心矩形（上/下/左/右边）拼成，
 *         四条边在四个角会重叠绘制一次，颜色相同时无影响。
 * @note   越界部分由 TFT_FillRect 自动裁剪。
 */
void TFT_DrawRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    if (w == 0 || h == 0)
    {
        return;                                 /* 宽或高为 0，没有可画的边 */
    }
    TFT_FillRect(x, y, w, 1, color);                 /* 上边 */
    TFT_FillRect(x, (uint16_t)(y + h - 1), w, 1, color); /* 下边 */
    TFT_FillRect(x, y, 1, h, color);                 /* 左边 */
    TFT_FillRect((uint16_t)(x + w - 1), y, 1, h, color); /* 右边 */
}

/**
 * @brief  画空心圆（中点画圆算法）
 * @param  x0    圆心 x 坐标（可为负，超出屏幕的部分自动丢弃）
 * @param  y0    圆心 y 坐标
 * @param  r     半径（像素），<= 0 时不绘制
 * @param  color 线条颜色（RGB565）
 * @retval 无
 * @note   利用圆的八对称性：只需计算 1/8 圆弧，再镜像出其余 7 段，
 *         所以循环一圈就能画出完整圆。
 * @note   判别式初值 d = 3 - 2r，之后全部用整数递推，无浮点、无开方。
 */
void TFT_DrawCircle(int16_t x0, int16_t y0, int16_t r, uint16_t color)
{
    int16_t x = 0;              /* 从圆的最高点开始，x 为相对于圆心的偏移 */
    int16_t y = r;              /* 相当于 (0, r) 点 */
    int16_t d = 3 - 2 * r;      /* 中点判别式初值 */

    if (r <= 0)
    {
        return;                 /* 半径非法 */
    }

    while (x <= y)              /* 只画 1/8 圆弧（45° 分界） */
    {
        /* 利用圆的八对称性，一次画 8 个点：(±x,±y) 与 (±y,±x) */
        TFT_DrawPoint((uint16_t)(x0 + x), (uint16_t)(y0 + y), color);
        TFT_DrawPoint((uint16_t)(x0 - x), (uint16_t)(y0 + y), color);
        TFT_DrawPoint((uint16_t)(x0 + x), (uint16_t)(y0 - y), color);
        TFT_DrawPoint((uint16_t)(x0 - x), (uint16_t)(y0 - y), color);
        TFT_DrawPoint((uint16_t)(x0 + y), (uint16_t)(y0 + x), color);
        TFT_DrawPoint((uint16_t)(x0 - y), (uint16_t)(y0 + x), color);
        TFT_DrawPoint((uint16_t)(x0 + y), (uint16_t)(y0 - x), color);
        TFT_DrawPoint((uint16_t)(x0 - y), (uint16_t)(y0 - x), color);

        if (d < 0)
        {
            /* 中点在圆内：选正右方像素，判别式增量 4x+6 */
            d = d + 4 * x + 6;
        }
        else
        {
            /* 中点在圆外或圆上：选右下方像素，y 下移 */
            d = d + 4 * (x - y) + 10;
            y--;
        }
        x++;
    }
}

/**
 * @brief  画实心圆
 * @param  x0    圆心 x 坐标（可为负，超出屏幕的部分自动丢弃）
 * @param  y0    圆心 y 坐标
 * @param  r     半径（像素），<= 0 时不绘制
 * @param  color 填充颜色（RGB565）
 * @retval 无
 * @note   逐行计算该行圆的半宽 dx = floor(sqrt(r² - dy²))，
 *         然后用 TFT_FillRect 一次填一条横线，比逐点填充快得多。
 * @note   计算半宽使用整数乘法比较，避免调用 sqrt()。
 */
void TFT_FillCircle(int16_t x0, int16_t y0, int16_t r, uint16_t color)
{
    int16_t dy;             /* 当前行相对于圆心的 y 偏移，从 -r 到 +r */
    int16_t dx;             /* 当前行在圆内的半宽（最大 x 偏移） */

    if (r <= 0)
    {
        return;             /* 半径非法 */
    }

    /* 逐行计算半宽，然后用 FillRect 填充一条横线 */
    for (dy = -r; dy <= r; dy++)
    {
        dx = 0;
        /* 找到该行最右边的点：dx^2 + dy^2 <= r^2（用 32 位防溢出） */
        while ((int32_t)(dx + 1) * (dx + 1) + (int32_t)dy * dy <= (int32_t)r * r)
        {
            dx++;
        }
        /* 该行共 2*dx+1 个像素，从 x0-dx 开始画 */
        TFT_FillRect((uint16_t)(x0 - dx), (uint16_t)(y0 + dy),
                     (uint16_t)(2 * dx + 1), 1, color);
    }
}

/* ------------------------- 文字显示 ------------------------- */
/*
 * 使用 8x16 的 ASCII 点阵字库 OLED_F8x16（95 个可打印字符，0x20~0x7E）。
 * 字模按“列”存放：每个字符 16 字节，前 8 字节为上半部分（第 0~7 行），
 * 后 8 字节为下半部分（第 8~15 行）；每个字节的 bit0 对应最上面一行。
 * scale 用于整数倍放大，1 表示 8x16，2 表示 16x32，最大 4 倍（32x64）。
 */

/**
 * @brief  显示一个字符
 * @param  x     左上角 x 坐标（字符左边界，0 ~ tft_width-1）
 * @param  y     左上角 y 坐标（字符上边界）
 * @param  ch    要显示的字符，合法范围 0x20(' ') ~ 0x7E('~')，
 *               超出范围时统一显示成 '?'
 * @param  color 字体（前景）颜色，RGB565
 * @param  bg    背景颜色，RGB565；背景也会被绘制，可用来擦除旧内容
 * @param  scale 放大倍数，1~4；小于 1 按 1 处理，大于 4 按 4 处理
 * @retval 无
 * @note   字符必须完整落在屏幕内，否则整个字符不绘制（避免窗口越界花屏）。
 * @note   实际占用区域为 (8*scale) x (16*scale) 像素。
 * @note   实现要点：每个逻辑行先拼接成一条“行缓冲”（横向放大），
 *         再把同一条缓冲重复发送 scale 次（纵向放大）。
 * @warning 局部数组 row_buf 占 64 字节 + HAL 调用开销，
 *          在 FreeRTOS 任务中调用时请保证任务栈 >= 512 words。
 */
void TFT_ShowChar(uint16_t x, uint16_t y, char ch,
                  uint16_t color, uint16_t bg, uint8_t scale)
{
    const uint8_t *font;            /* 指向该字符 16 字节字模的首地址 */
    uint8_t row_buf[8 * 2 * 4];     /* 一行最多 8*4=32 像素，每像素 2 字节 */
    uint8_t row, col, s;            /* row: 逻辑行；col: 列；s: 放大循环变量 */
    uint16_t idx;                   /* row_buf 的写指针（字节偏移） */

    /* 放大倍数限制在 1~4，避免缓冲区越界 */
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;

    /* 字符越界统一显示成 '?' */
    if (ch < ' ' || ch > '~')
    {
        ch = '?';
    }

    /* 字符必须完整显示在屏幕上，否则直接放弃（避免窗口越界导致花屏） */
    if ((uint32_t)x + 8 * scale > tft_width ||
        (uint32_t)y + 16 * scale > tft_height)
    {
        return;
    }

    /* 取出该字符的 16 字节字模：字库从 ' ' 开始，所以要减去 0x20 */
    font = OLED_F8x16[(uint8_t)(ch - ' ')];

    /* 逐行绘制：先处理 16 个逻辑行，再按 scale 纵向重复 */
    for (row = 0; row < 16; row++)
    {
        idx = 0;

        /* 每个逻辑行由 8 个点组成 */
        for (col = 0; col < 8; col++)
        {
            /*
             * row < 8 时取字模前半部分，否则取后半部分。
             * 每个字节的 bit0 对应最上面一行。
             */
            uint8_t bits = (row < 8) ? font[col] : font[col + 8];
            uint8_t on   = (bits >> (row & 0x07)) & 0x01;   /* 取出该行该列的点 */
            uint16_t px  = on ? color : bg;                 /* 1 -> 前景色，0 -> 背景色 */

            /* 横向放大：同一个颜色重复 scale 次（高字节在前） */
            for (s = 0; s < scale; s++)
            {
                row_buf[idx++] = (uint8_t)(px >> 8);
                row_buf[idx++] = (uint8_t)(px & 0xFF);
            }
        }

        /* 纵向放大：同一条数据重复写入 scale 行 */
        for (s = 0; s < scale; s++)
        {
            uint16_t py = (uint16_t)(y + row * scale + s);  /* 当前实际屏幕行 */
            /* 窗口宽度为 8*scale，高度为 1 行 */
            TFT_SetWindow(x, py, (uint16_t)(x + 8 * scale - 1), py);

            TFT_CS_LOW();
            TFT_DC_DATA();
            SPI_WriteBuff(row_buf, idx);    /* idx = 8*scale*2 字节 */
            TFT_CS_HIGH();
        }
    }
}

/**
 * @brief  显示字符串
 * @param  x     起始左上角 x 坐标（第一行左边界）
 * @param  y     起始左上角 y 坐标（第一行上边界）
 * @param  str   以 '\0' 结尾的 ASCII 字符串，不可为 NULL
 * @param  color 字体颜色，RGB565
 * @param  bg    背景颜色，RGB565
 * @param  scale 放大倍数，1~4（内部自动限幅）
 * @retval 无
 * @note   支持 '\n' 换行：回到起始列并向下移动一个字符高度 (16*scale)。
 * @note   行尾放不下时自动换行；一旦下一行超出屏幕底部就停止绘制。
 * @note   字符间距即为字符宽度 8*scale，没有额外字间距。
 * @note   每个字符单独调用 TFT_ShowChar，因此逐字刷新会闪烁，
 *         需要无闪烁刷新时可先填充背景再整体重绘。
 */
void TFT_ShowString(uint16_t x, uint16_t y, const char *str,
                    uint16_t color, uint16_t bg, uint8_t scale)
{
    uint16_t start_x = x;       /* 记录起始列，换行时回到这里 */

    if (str == NULL)
    {
        return;                 /* 空指针保护 */
    }

    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;

    while (*str != '\0')
    {
        if (*str == '\n')
        {
            /* 换行：回到起始列，向下移动一个字符高度 */
            x = start_x;
            y = (uint16_t)(y + 16 * scale);
            str++;
            continue;
        }

        /* 当前行放不下就自动换行 */
        if ((uint32_t)x + 8 * scale > tft_width)
        {
            x = start_x;
            y = (uint16_t)(y + 16 * scale);
        }

        /* 超出屏幕底部就不用再画了 */
        if ((uint32_t)y + 16 * scale > tft_height)
        {
            break;
        }

        TFT_ShowChar(x, y, *str, color, bg, scale);     /* 绘制当前字符 */

        x = (uint16_t)(x + 8 * scale);                  /* 光标右移一个字符宽 */
        str++;
    }
}

/**
 * @brief  计算 10 的 n 次方
 * @param  n 指数，0 ~ 9（10^10 会超出 uint32_t 范围）
 * @return 10^n，例如 n=0 返回 1，n=3 返回 1000
 * @note   仅供 TFT_ShowNum 拆位使用；调用方已把 len 限制在 1~10，
 *         所以实际最大只用 10^9。
 */
static uint32_t TFT_Pow10(uint8_t n)
{
    uint32_t result = 1;
    while (n--)
    {
        result *= 10;
    }
    return result;
}

/**
 * @brief  显示固定长度的无符号十进制数（高位补 0）
 * @param  x     数字左上角 x 坐标
 * @param  y     数字左上角 y 坐标
 * @param  num   要显示的数值，0 ~ 4294967295
 * @param  len   显示位数，1~10；不足补前导 0，超出则只显示低位
 * @param  color 字体颜色，RGB565
 * @param  bg    背景颜色，RGB565
 * @param  scale 放大倍数，1~4
 * @retval 无
 * @note   总占用宽度为 len * 8 * scale 像素，高度 16 * scale 像素。
 * @note   每位数字用除法取余得到，例如 len=4、num=42 显示 "0042"。
 */
void TFT_ShowNum(uint16_t x, uint16_t y, uint32_t num, uint8_t len,
                 uint16_t color, uint16_t bg, uint8_t scale)
{
    uint8_t i;

    if (len < 1) len = 1;
    if (len > 10) len = 10;             /* 最多 10 位，避免 TFT_Pow10 溢出 */

    for (i = 0; i < len; i++)
    {
        /* 取第 (len-1-i) 位的数字：先整除权重再对 10 取余 */
        char ch = (char)(num / TFT_Pow10((uint8_t)(len - i - 1)) % 10 + '0');
        TFT_ShowChar((uint16_t)(x + i * 8 * scale), y, ch, color, bg, scale);
    }
}

/**
 * @brief  显示固定长度的有符号十进制数
 * @param  x     符号左上角 x 坐标
 * @param  y     数字左上角 y 坐标
 * @param  num   要显示的数值（int32_t）
 * @param  len   数字位数（不含符号），1~10
 * @param  color 字体颜色，RGB565
 * @param  bg    背景颜色，RGB565
 * @param  scale 放大倍数，1~4
 * @retval 无
 * @note   正数显示 '+'，负数显示 '-'（注意正数不是空格，而是真正的加号）。
 * @note   总占用宽度为 (len + 1) * 8 * scale 像素。
 * @warning 当 num 为 INT32_MIN(-2147483648) 时取负会溢出，
 *          实际使用中请避免该极端值。
 */
void TFT_ShowSignedNum(uint16_t x, uint16_t y, int32_t num, uint8_t len,
                       uint16_t color, uint16_t bg, uint8_t scale)
{
    uint32_t value;         /* 绝对值，统一按无符号方式拆位 */
    char sign;              /* '+' 或 '-' */

    if (num >= 0)
    {
        sign  = '+';
        value = (uint32_t)num;
    }
    else
    {
        sign  = '-';
        value = (uint32_t)(-num);
    }

    /* 先画符号 */
    TFT_ShowChar(x, y, sign, color, bg, scale);

    /* 再画数字，整体右移一个字符宽度给符号腾位置 */
    TFT_ShowNum((uint16_t)(x + 8 * scale), y, value, len, color, bg, scale);
}

/**
 * @brief  显示固定长度的十六进制数（高位补 0）
 * @param  x     数字左上角 x 坐标
 * @param  y     数字左上角 y 坐标
 * @param  num   要显示的数值（按 32 位无符号解释）
 * @param  len   显示位数，1~8（每位 4 bit）；不足补 0，超出只显示低位
 * @param  color 字体颜色，RGB565
 * @param  bg    背景颜色，RGB565
 * @param  scale 放大倍数，1~4
 * @retval 无
 * @note   使用大写字母 A~F，例如 len=4、num=0x1A2B 显示 "1A2B"。
 */
void TFT_ShowHexNum(uint16_t x, uint16_t y, uint32_t num, uint8_t len,
                    uint16_t color, uint16_t bg, uint8_t scale)
{
    uint8_t i;

    if (len < 1) len = 1;
    if (len > 8) len = 8;               /* 32 位最多 8 个十六进制位 */

    for (i = 0; i < len; i++)
    {
        /* 从高位到低位依次取 4 bit */
        uint8_t nibble = (uint8_t)((num >> ((len - i - 1) * 4)) & 0x0F);
        /* 0~9 转 '0'~'9'，10~15 转 'A'~'F' */
        char ch = (nibble < 10) ? (char)(nibble + '0') : (char)(nibble - 10 + 'A');
        TFT_ShowChar((uint16_t)(x + i * 8 * scale), y, ch, color, bg, scale);
    }
}

/* ------------------------- 图片显示 ------------------------- */

/**
 * @brief  显示一张 RGB565 图片
 * @param  x   图片左上角 x 坐标（0 ~ tft_width-1）
 * @param  y   图片左上角 y 坐标（0 ~ tft_height-1）
 * @param  w   图片原始宽度（像素），同时作为数组的行跨度 stride
 * @param  h   图片原始高度（像素）
 * @param  pic 指向 RGB565 图片数据的指针，按行优先排列，共 w*h 个 uint16_t；
 *             内存中为 CPU 小端格式，函数内部会转成高字节先发
 * @retval 无
 * @note   自动裁剪：图片超出屏幕右侧/底部时只显示可见部分，
 *         但行跨度始终按原始宽度 w 计算，所以裁剪不会导致行错位。
 * @note   逐行发送，每行按缓冲区容量（TFT_MAX_WIDTH 像素）分段。
 * @warning 图片数据量较大（整屏 240x320 为 150KB），通常放在 Flash 中；
 *          本函数使用共享缓冲区 s_pix_buf，多任务并发调用会花屏。
 */
void TFT_ShowPicture(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                     const uint16_t *pic)
{
    uint16_t cols, rows;            /* 屏幕内实际可见的列数 / 行数 */
    uint16_t row, done, i;          /* row: 当前行；done: 本行已发送列数；i: 循环变量 */

    if (pic == NULL || w == 0 || h == 0)
    {
        return;                     /* 参数非法 */
    }
    if (x >= tft_width || y >= tft_height)
    {
        return;                     /* 左上角已在屏幕外 */
    }

    /* 计算屏幕上实际能显示的区域 */
    cols = w;
    if ((uint32_t)x + cols > tft_width)
    {
        cols = tft_width - x;       /* 裁掉右侧超出部分 */
    }
    rows = h;
    if ((uint32_t)y + rows > tft_height)
    {
        rows = tft_height - y;      /* 裁掉底部超出部分 */
    }

    /* 一次性设置整个可见区域的窗口 */
    TFT_SetWindow(x, y, (uint16_t)(x + cols - 1), (uint16_t)(y + rows - 1));

    TFT_CS_LOW();
    TFT_DC_DATA();

    /* 一行一行发送，遇到缓冲区上限时分段发送 */
    for (row = 0; row < rows; row++)
    {
        /* 行起点：始终按原始宽度 w 偏移，保证裁剪后仍对齐 */
        const uint16_t *line = pic + (uint32_t)row * w;

        done = 0;
        while (done < cols)
        {
            /* 本次最多打包 TFT_MAX_WIDTH 个像素（缓冲区上限） */
            uint16_t n = (uint16_t)(cols - done);
            if (n > TFT_MAX_WIDTH)
            {
                n = TFT_MAX_WIDTH;
            }

            /* 把 uint16_t 颜色拆成 SPI 需要的高字节、低字节顺序 */
            for (i = 0; i < n; i++)
            {
                uint16_t c = line[done + i];
                s_pix_buf[i * 2]     = (uint8_t)(c >> 8);       /* 高字节 */
                s_pix_buf[i * 2 + 1] = (uint8_t)(c & 0xFF);     /* 低字节 */
            }
            SPI_WriteBuff(s_pix_buf, (uint16_t)(n * 2));

            done = (uint16_t)(done + n);
        }
    }

    TFT_CS_HIGH();
}

/* ------------------------- 演示函数 ------------------------- */

/**
 * @brief  TFT 综合演示
 * @retval 无
 * @note   包含：清屏、颜色块、文字、直线、矩形、圆。
 *         用于验证接线、方向、颜色顺序和字库是否正常。
 * @note   整个函数耗时约数百毫秒（阻塞发送），建议只在开机时调用一次，
 *         不要放在高频循环或中断中。
 * @note   若显示颜色红蓝互换，请把 TFT_MADCTL_BGR 改为 0x08；
 *         若黑白颠倒，请把 TFT_USE_INVERSION 改为 1。
 */
void TFT_Test(void)
{
    uint16_t w = TFT_GetWidth();        /* 当前屏幕宽度，便于横竖屏自适应 */

    /* 1. 清屏 */
    TFT_Fill(TFT_BLACK);

    /* 2. 顶部标题栏：深蓝色背景 + 白色标题 */
    TFT_FillRect(0, 0, w, 44, TFT_NAVY);
    TFT_ShowString(8, 6, "STM32F103", TFT_WHITE, TFT_NAVY, 2);
    TFT_ShowString(180, 10, "2026", TFT_YELLOW, TFT_NAVY, 1);
    TFT_ShowString(8, 48, "ST7789 240x320 TFT", TFT_CYAN, TFT_BLACK, 1);
    TFT_ShowString(8, 64, "SPI1 18MHz  RGB565", TFT_CYAN, TFT_BLACK, 1);

    /* 3. 五个颜色块：验证红绿蓝黄品红是否显示正确 */
    TFT_FillRect(8,   92, 40, 28, TFT_RED);
    TFT_FillRect(54,  92, 40, 28, TFT_GREEN);
    TFT_FillRect(100, 92, 40, 28, TFT_BLUE);
    TFT_FillRect(146, 92, 40, 28, TFT_YELLOW);
    TFT_FillRect(192, 92, 40, 28, TFT_MAGENTA);

    /* 4. 给色块加白色边框：验证画矩形接口 */
    TFT_DrawRect(8,   92, 40, 28, TFT_WHITE);
    TFT_DrawRect(54,  92, 40, 28, TFT_WHITE);
    TFT_DrawRect(100, 92, 40, 28, TFT_WHITE);
    TFT_DrawRect(146, 92, 40, 28, TFT_WHITE);
    TFT_DrawRect(192, 92, 40, 28, TFT_WHITE);

    /* 5. 文字说明：验证字符/字符串显示 */
    TFT_ShowString(8, 130, "Red Green Blue", TFT_WHITE, TFT_BLACK, 1);
    TFT_ShowString(8, 146, "Yellow  Magenta", TFT_WHITE, TFT_BLACK, 1);

    /* 6. 空心圆 + 实心圆：验证画圆接口 */
    TFT_DrawCircle(65, 205, 40, TFT_WHITE);
    TFT_FillCircle(65, 205, 30, TFT_ORANGE);

    /* 7. 矩形 + 对角线：验证直线绘制 */
    TFT_DrawRect(125, 165, 100, 80, TFT_GREEN);
    TFT_DrawLine(125, 165, 224, 244, TFT_GREEN);
    TFT_DrawLine(224, 165, 125, 244, TFT_GREEN);

    /* 8. 底部文字：验证放大显示与颜色 */
    TFT_ShowString(8, 258, "Hello, TFT!", TFT_YELLOW, TFT_BLACK, 2);
    TFT_ShowString(8, 300, "KEY2: Suspend/Resume", TFT_LIGHTGREY, TFT_BLACK, 1);
}
