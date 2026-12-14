//
// Created by Administrator on 2026/9/21.
//

#ifndef FREE_RTOS_TEST_TTL_H
#define FREE_RTOS_TEST_TTL_H

#define EN_USART1_RX            1           //使能USART1串口接收中断
#define RXBUFFERSIZE            1           //HAL库串口中断函数接收缓冲最大字节数
#define USART_RX_BUF_SIZE       64         //串口接收缓冲最大字节数

void USART1_IT_Init(void);
void UART_print(const char* pData,...);
void UART_print_IT(const char* pData,...);

#endif //FREE_RTOS_TEST_TTL_H
