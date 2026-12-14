#ifndef __SPI_H
#define __SPI_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include <stdint.h>

/*
 * SPI1 句柄由 CubeMX 在 main.c 中定义：
 *     SPI_HandleTypeDef hspi1;
 * 这里用 extern 声明，其他文件包含 SPI.h 后就能直接使用。
 */
extern SPI_HandleTypeDef hspi1;

/**
 * @brief  通过 SPI1 发送一个字节（阻塞方式）
 * @param  data 要发送的字节
 * @note   使用 HAL_SPI_Transmit 实现，等待发送完成才返回。
 *         只用于 TFT 这类对速度要求不极端、但要求简单的场景。
 */
void SPI_WriteByte(uint8_t data);

/**
 * @brief  通过 SPI1 连续发送一段数据（阻塞方式）
 * @param  buf 数据缓冲区首地址
 * @param  len 要发送的字节数（1 ~ 65535）
 */
void SPI_WriteBuff(const uint8_t *buf, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* __SPI_H */
