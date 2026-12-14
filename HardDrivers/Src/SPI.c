#include "SPI.h"

/*
 * SPI1 硬件初始化由 CubeMX 生成的 MX_SPI1_Init() 完成：
 *   - 主机模式、8 位数据、CPOL=Low、CPHA=1Edge
 *   - 软件 NSS、MSB first、72MHz / 4 = 18MHz
 * 本文件只提供“发数据”的简单封装，供 TFT 驱动调用。
 */

/**
 * @brief  SPI 发送一个字节
 * @param  data 要发送的数据
 * @retval 无
 */
void SPI_WriteByte(uint8_t data)
{
    /* HAL_MAX_DELAY：一直等待直到发送完成（超时时间无限大） */
    HAL_SPI_Transmit(&hspi1, &data, 1, HAL_MAX_DELAY);
}

/**
 * @brief  SPI 连续发送多个字节
 * @param  buf 数据缓冲区
 * @param  len 字节数
 * @retval 无
 */
void SPI_WriteBuff(const uint8_t *buf, uint16_t len)
{
    if (buf == NULL || len == 0)
    {
        return;
    }

    /*
     * HAL_SPI_Transmit 的 Size 参数是 uint16_t，
     * 所以一次最多发送 65535 字节。TFT 驱动内部的缓冲区都远小于这个值。
     */
    HAL_SPI_Transmit(&hspi1, (uint8_t *)buf, len, HAL_MAX_DELAY);
}
