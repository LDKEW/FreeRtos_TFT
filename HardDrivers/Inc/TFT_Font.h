#ifndef __TFT_FONT_H
#define __TFT_FONT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/*
 * 8x16 ASCII 点阵字库（字符范围 0x20 ~ 0x7E，共 95 个字符）
 *
 * 数据实际定义在 OLED_Font.h 中（OLED.c 会包含它），
 * 这里使用 extern 引用，避免同一份字库在 Flash 中存两份。
 *
 * 字模格式说明（每个字符 16 字节）：
 *   [0] ~ [7]  ：字符上半部分（8 行），每个字节表示一列，bit0 在最上面
 *   [8] ~ [15] ：字符下半部分（8 行），格式同上
 *
 * 例如要取字符 'A' 的第 col 列上半部分：OLED_F8x16['A' - ' '][col]
 */
extern const uint8_t OLED_F8x16[][16];

#ifdef __cplusplus
}
#endif

#endif /* __TFT_FONT_H */
