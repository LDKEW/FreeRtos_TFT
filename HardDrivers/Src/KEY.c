#include "KEY.h"

/* 按键状态 */
typedef enum {
    KEY_STATE_IDLE = 0,     /* 未按下 */
    KEY_STATE_PRESSED       /* 已确认按下，等待释放 */
} KEY_State_t;

/* 按键硬件配置 */
typedef struct {
    GPIO_TypeDef  *port;
    uint16_t       pin;
    GPIO_PinState  active_level;    /* 按下时的电平 */
    uint8_t        value;           /* 键值 */
} KEY_Cfg_t;

/* 按键运行时数据 */
typedef struct {
    KEY_State_t state;
    uint8_t     cnt;        /* 消抖计数 */
    uint16_t    hold_ms;    /* 按住时间 */
    uint8_t     long_sent;  /* 长按事件已上报 */
} KEY_Run_t;

/*
 * 按键配置表
 */
static KEY_Cfg_t key_cfg[KEY_NUM] = {
    { KEY2_GPIO_Port, KEY2_Pin, GPIO_PIN_RESET, KEY2_VALUE },
};

static KEY_Run_t key_run[KEY_NUM];
static uint32_t  key_last_tick;

void KEY_Init(void)
{
    for (uint8_t i = 0; i < KEY_NUM; i++)
    {
        key_run[i].state     = KEY_STATE_IDLE;
        key_run[i].cnt       = 0;
        key_run[i].hold_ms   = 0;
        key_run[i].long_sent = 0;
    }
    key_last_tick = HAL_GetTick();
}

void KEY_SetValue(KEY_Index_t idx, uint8_t value)
{
    if ((uint8_t)idx < KEY_NUM)
    {
        key_cfg[idx].value = value;
    }
}

uint8_t KEY_Scan(void)
{
    uint32_t now = HAL_GetTick();
    uint8_t  ret = KEY_NONE;

    /* 未到扫描周期直接返回，不阻塞 */
    if ((now - key_last_tick) < KEY_SCAN_PERIOD_MS)
    {
        return KEY_NONE;
    }
    key_last_tick = now;

    for (uint8_t i = 0; i < KEY_NUM; i++)
    {
        uint8_t pressed = (HAL_GPIO_ReadPin(key_cfg[i].port, key_cfg[i].pin)
                           == key_cfg[i].active_level);
        KEY_Run_t *k = &key_run[i];

        switch (k->state)
        {
        case KEY_STATE_IDLE:
            if (pressed)
            {
                if (k->cnt < KEY_DEBOUNCE_COUNT)
                {
                    k->cnt++;
                }
                /* 消抖完成；若本轮已有其他键事件，则保持计数，下一轮再上报 */
                if (k->cnt >= KEY_DEBOUNCE_COUNT && ret == KEY_NONE)
                {
                    k->state     = KEY_STATE_PRESSED;
                    k->cnt       = 0;
                    k->hold_ms   = 0;
                    k->long_sent = 0;
                    ret          = key_cfg[i].value;
                }
            }
            else
            {
                k->cnt = 0;
            }
            break;

        case KEY_STATE_PRESSED:
            if (pressed)
            {
                k->cnt = 0;     /* 释放消抖计数清零 */
#if KEY_LONG_ENABLE
                if (k->hold_ms < 0xFFFF - KEY_SCAN_PERIOD_MS)
                {
                    k->hold_ms += KEY_SCAN_PERIOD_MS;
                }
                if (!k->long_sent && k->hold_ms >= KEY_LONG_PRESS_MS && ret == KEY_NONE)
                {
                    k->long_sent = 1;
                    ret = key_cfg[i].value | KEY_LONG_FLAG;
                }
#endif
            }
            else
            {
                if (++k->cnt >= KEY_DEBOUNCE_COUNT)
                {
                    k->state = KEY_STATE_IDLE;
                    k->cnt   = 0;
                }
            }
            break;

        default:
            k->state = KEY_STATE_IDLE;
            k->cnt   = 0;
            break;
        }
    }

    return ret;
}
