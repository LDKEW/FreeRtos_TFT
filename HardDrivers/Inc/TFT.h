#ifndef __TFT_H
#define __TFT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ============================ 屏幕参数 ============================ */
#define TFT_WIDTH               240     /* 竖屏宽度 */
#define TFT_HEIGHT              320     /* 竖屏高度 */
#define TFT_MAX_WIDTH           320     /* 旋转后最大宽度，用于内部缓冲区大小 */

/* ============================ RGB565 常用颜色 ============================ */
/* ST7789 使用 16 位 RGB565：R5 + G6 + B5                               */
#define TFT_BLACK               0x0000
#define TFT_NAVY                0x000F
#define TFT_DARKGREEN           0x03E0
#define TFT_DARKCYAN            0x03EF
#define TFT_MAROON              0x7800
#define TFT_PURPLE              0x780F
#define TFT_OLIVE               0x7BE0
#define TFT_LIGHTGREY           0xC618
#define TFT_DARKGREY            0x7BEF
#define TFT_BLUE                0x001F
#define TFT_GREEN               0x07E0
#define TFT_CYAN                0x07FF
#define TFT_RED                 0xF800
#define TFT_MAGENTA             0xF81F
#define TFT_YELLOW              0xFFE0
#define TFT_WHITE               0xFFFF
#define TFT_ORANGE              0xFD20
#define TFT_GREENYELLOW         0xAFE5
#define TFT_PINK                0xF81F

/* ============================ 初始化与基础控制 ============================ */

/**
 * @brief  TFT 初始化（ST7789，240x320，SPI）
 * @note   调用前必须先执行 MX_SPI1_Init()，并保证 RST/DC/CS 引脚已配置为输出。
 *         初始化完成后屏幕为黑屏，方向为竖屏（0 度）。
 */
void TFT_Init(void);

/**
 * @brief  设置屏幕旋转方向
 * @param  rotation 0: 竖屏 240x320
 *                  1: 横屏 320x240
 *                  2: 竖屏翻转 240x320
 *                  3: 横屏翻转 320x240
 */
void TFT_SetRotation(uint8_t rotation);

/**
 * @brief  获取当前屏幕宽度（会随旋转方向变化）
 */
uint16_t TFT_GetWidth(void);

/**
 * @brief  获取当前屏幕高度（会随旋转方向变化）
 */
uint16_t TFT_GetHeight(void);

/* ============================ 绘图函数 ============================ */

/**
 * @brief  整屏填充一种颜色
 */
void TFT_Fill(uint16_t color);

/**
 * @brief  填充矩形区域
 * @param  x,y   左上角坐标
 * @param  w,h   宽度和高度
 * @param  color 颜色（RGB565）
 */
void TFT_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);

/**
 * @brief  画一个点
 */
void TFT_DrawPoint(uint16_t x, uint16_t y, uint16_t color);

/**
 * @brief  画一条直线（Bresenham 算法，支持任意方向）
 */
void TFT_DrawLine(int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t color);

/**
 * @brief  画矩形边框
 */
void TFT_DrawRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);

/**
 * @brief  画圆（空心）
 * @param  x0,y0 圆心坐标
 * @param  r     半径
 */
void TFT_DrawCircle(int16_t x0, int16_t y0, int16_t r, uint16_t color);

/**
 * @brief  画实心圆
 */
void TFT_FillCircle(int16_t x0, int16_t y0, int16_t r, uint16_t color);

/* ============================ 文字显示（8x16 ASCII 字库） ============================ */

/**
 * @brief  显示一个字符
 * @param  x,y   左上角坐标
 * @param  ch    要显示的字符（0x20 ~ 0x7E）
 * @param  color 字体颜色
 * @param  bg    背景颜色（会连同字符背景一起绘制，可覆盖旧内容）
 * @param  scale 放大倍数（1~4），1 表示 8x16，2 表示 16x32
 */
void TFT_ShowChar(uint16_t x, uint16_t y, char ch,
                  uint16_t color, uint16_t bg, uint8_t scale);

/**
 * @brief  显示字符串（支持 '\n' 换行）
 * @param  x,y   字符串左上角坐标
 * @param  str   以 '\0' 结尾的字符串
 * @param  color 字体颜色
 * @param  bg    背景颜色
 * @param  scale 放大倍数（1~4）
 */
void TFT_ShowString(uint16_t x, uint16_t y, const char *str,
                    uint16_t color, uint16_t bg, uint8_t scale);

/**
 * @brief  显示固定长度的无符号十进制数字（高位补 0）
 * @param  num   要显示的数字
 * @param  len   显示位数（1~10）
 */
void TFT_ShowNum(uint16_t x, uint16_t y, uint32_t num, uint8_t len,
                 uint16_t color, uint16_t bg, uint8_t scale);

/**
 * @brief  显示固定长度的有符号十进制数字（带 +/- 号）
 * @param  num   要显示的数字
 * @param  len   数字位数（不含符号）
 */
void TFT_ShowSignedNum(uint16_t x, uint16_t y, int32_t num, uint8_t len,
                       uint16_t color, uint16_t bg, uint8_t scale);

/**
 * @brief  显示固定长度的十六进制数字（高位补 0）
 * @param  num   要显示的数字
 * @param  len   显示位数（1~8）
 */
void TFT_ShowHexNum(uint16_t x, uint16_t y, uint32_t num, uint8_t len,
                    uint16_t color, uint16_t bg, uint8_t scale);

/* ============================ 图片显示 ============================ */

/**
 * @brief  显示一张 RGB565 图片
 * @param  x,y 图片左上角坐标
 * @param  w,h 图片宽高（像素）
 * @param  pic RGB565 数据数组，按行优先存放（CPU 小端格式，函数内部会转成大端发送）
 * @note   图片数据量很大时（例如整屏 240x320），Flash 占用为 w*h*2 字节。
 */
void TFT_ShowPicture(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                     const uint16_t *pic);

/* ============================ 演示函数 ============================ */

/**
 * @brief  TFT 综合演示：颜色、文字、线条、矩形、圆等
 * @note   在 main() 中调用 TFT_Init() 之后调用一次即可。
 */
void TFT_Test(void);

#ifdef __cplusplus
}
#endif

#endif /* __TFT_H */
