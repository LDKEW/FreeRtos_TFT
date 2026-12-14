//
// Created by Administrator on 2026/9/21.
//
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "main.h"

uint8_t RxBuffer[RXBUFFERSIZE];                 //HAL库串口中断函数接收缓冲区
uint8_t USART_RX_BUF[USART_RX_BUF_SIZE];        //串口接收缓冲区
uint16_t USART_RX_STA = 0;                      //串口接收状态

extern UART_HandleTypeDef huart1;
extern QueueHandle_t Message_Queue_Handle;

void USART1_IT_Init(void)
{
#if EN_USART1_RX
    HAL_UART_Receive_IT(&huart1,(uint8_t *)RxBuffer,RXBUFFERSIZE);
    UART_print("USART1 Receive Interrupt Enable!\n");
#endif
}

void UART_print(const char* pData,...)
{
    char buf[128];
    va_list ap;

    va_start(ap, pData);
    int n = vsnprintf(buf, sizeof(buf), pData, ap);
    va_end(ap);

    if (n < 0)
    {
        return;
    }

    size_t len;
    if ((size_t)n >= sizeof(buf))
    {
        len = sizeof(buf) - 1;
    }
    else
    {
        len = (size_t)n;
    }

    HAL_UART_Transmit(&huart1,(const uint8_t *)buf,len,50);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance != USART1)
    {
        return;
    }

    uint8_t ch = RxBuffer[0];

    if ((USART_RX_STA & 0x8000) == 0)       //检查发送完成
    {
        if (ch == '\n')                     //收到 '\n' 表示一帧结束，兼容 "\r\n" 和 "\n"
        {
            if ((USART_RX_STA & 0x3FFF) > 0)
            {
                USART_RX_STA |= 0x8000;
            }
        }
        else if (ch != '\r')                //忽略 '\r'
        {
            uint16_t len = USART_RX_STA & 0x3FFF;
            if (len < (USART_RX_BUF_SIZE - 1))
            {
                USART_RX_BUF[len] = ch;
                USART_RX_STA++;
            }
            else
            {
                USART_RX_STA |= 0x8000;     //缓冲区满，也按一帧处理
            }
        }
    }

    HAL_UART_Receive_IT(&huart1,(uint8_t *)RxBuffer,RXBUFFERSIZE);

    if (USART_RX_STA & 0x8000)
    {
        BaseType_t xHigherPriorityTaskWoken = pdFALSE;
        USART_RX_BUF[USART_RX_STA & 0x3FFF] = '\0';
        if (Message_Queue_Handle != NULL)
        {
            xQueueSendFromISR(Message_Queue_Handle, USART_RX_BUF, &xHigherPriorityTaskWoken);
        }
        memset(USART_RX_BUF, 0, USART_RX_BUF_SIZE);
        USART_RX_STA = 0;
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}