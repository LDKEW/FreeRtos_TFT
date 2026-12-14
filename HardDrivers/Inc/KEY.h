#ifndef __KEY_H
#define __KEY_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include <stdint.h>

/* ---------------- 自定义键值（可随意修改，不要用 0，0 表示无按键） ---------------- */
#define KEY_NONE            0
#define KEY0_VALUE          1
#define KEY1_VALUE          2
#define KEY2_VALUE          3
#define KEY_UP_VALUE        4

/* ---------------- 参数配置 ---------------- */
/*
 * 注意：TFT 占用了 PA4/PA5/PA7，原 KEY0/KEY1/KEY_UP 已不可用，
 * 当前仅保留 KEY2(PA6)。KEY0/KEY1/KEY_UP 的键值宏仍保留，
 * 便于 main.c 中的旧代码继续编译。
 */
#define KEY_NUM             1       /* 实际可用按键数量 */
#define KEY_SCAN_PERIOD_MS  20      /* 扫描周期(ms)，KEY_Scan 内部自行限速，可以调用得更频繁 */
#define KEY_DEBOUNCE_COUNT  3       /* 连续 N 次采样一致才算有效，消抖时间 = N * 周期 */
#define KEY_LONG_ENABLE     0       /* 1: 启用长按事件  0: 关闭 */
#define KEY_LONG_PRESS_MS   1000    /* 长按判定时间(ms) */
#define KEY_LONG_FLAG       0x80    /* 长按事件 = 键值 | KEY_LONG_FLAG */

/* 按键索引（与 KEY.c 中配置表顺序一致） */
typedef enum {
    KEY_IDX_2 = 0
} KEY_Index_t;

/**
 * @brief  复位按键状态（GPIO 已由 CubeMX 初始化，这里只清状态机）
 */
void KEY_Init(void);

/**
 * @brief  非阻塞按键扫描，在主循环或定时器中反复调用即可
 * @retval KEY_NONE       : 本次无按键事件
 *         键值           : 按下事件（消抖后只触发一次）
 *         键值|KEY_LONG_FLAG : 长按事件（按住超过 KEY_LONG_PRESS_MS 触发一次）
 */
uint8_t KEY_Scan(void);

/**
 * @brief  运行时修改某个按键的键值
 */
void KEY_SetValue(KEY_Index_t idx, uint8_t value);

#ifdef __cplusplus
}
#endif

#endif /* __KEY_H */
