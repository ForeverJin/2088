/************************************************************************************************/
/**
* @file               std_i2c.h
* @author             MCU Ecosystem Development Team
* @brief              I2C STD库驱动头文件。
*                     提供I2C相关的STD库操作函数声明、数据类型以及常量的定义。                         
*                     
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef STD_I2C_H
#define STD_I2C_H

/************************************************************************************************/
/** 
* @addtogroup STD_Driver
* @{
*/

/**
* @defgroup I2C I2C
* @brief I2C接口的STD库驱动
* @{
*/
/************************************************************************************************/


#ifdef __cplusplus
 extern "C" {
#endif

/*------------------------------------includes--------------------------------------------------*/
#include "std_common.h"

/*------------------------------------type define-----------------------------------------------*/
     
/************************************************************************************************/
/**
* @defgroup I2C_Types I2C Types
* @brief    I2C数据类型定义
* @{
*/
/************************************************************************************************/
/**
* @brief  I2C初始化结构体定义
*/
typedef struct
{
    uint32_t digital_filter;        /**< 数字滤波器配置
                                            @arg I2C_DIGITALFILTER_DISABLE ...                           */
    
    uint32_t address1;              /**< I2C设备地址1                                                    */
    
    uint32_t control_mode;          /**< I2C控制模式                                                     
                                            @arg I2C_CONTROL_MULTI_BYTES
                                            @arg I2C_CONTROL_SINGLE_BYTE                                 */
    
    uint32_t acknowledge_type;      /**< 应答模式配置                                                    
                                            @arg I2C_DATA_ACK                                            
                                            @arg I2C_DATA_NACK                                           */
}std_i2c_init_t;

/** 
* @} 
*/
/*--------------------------------------------define--------------------------------------------*/

/************************************************************************************************/
/**
* @defgroup I2C_Constants I2C Constants
* @brief    I2C常量定义及宏定义
* @{
*
*/
/************************************************************************************************/
/* 数字滤波器配置 */
#define I2C_DIGITALFILTER_DISABLE       I2C_CR1_DNF_DISABLE         /**< 数字滤波器禁止             */
#define I2C_DIGITALFILTER_1CLK          I2C_CR1_DNF_1CLK            /**< 滤除小于1个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_2CLK          I2C_CR1_DNF_2CLK            /**< 滤除小于2个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_3CLK          I2C_CR1_DNF_3CLK            /**< 滤除小于3个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_4CLK          I2C_CR1_DNF_4CLK            /**< 滤除小于4个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_5CLK          I2C_CR1_DNF_5CLK            /**< 滤除小于5个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_6CLK          I2C_CR1_DNF_6CLK            /**< 滤除小于6个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_7CLK          I2C_CR1_DNF_7CLK            /**< 滤除小于7个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_8CLK          I2C_CR1_DNF_8CLK            /**< 滤除小于8个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_9CLK          I2C_CR1_DNF_9CLK            /**< 滤除小于9个I2C_KCLK的噪声  */
#define I2C_DIGITALFILTER_10CLK         I2C_CR1_DNF_10CLK           /**< 滤除小于10个I2C_KCLK的噪声 */
#define I2C_DIGITALFILTER_11CLK         I2C_CR1_DNF_11CLK           /**< 滤除小于11个I2C_KCLK的噪声 */
#define I2C_DIGITALFILTER_12CLK         I2C_CR1_DNF_12CLK           /**< 滤除小于12个I2C_KCLK的噪声 */
#define I2C_DIGITALFILTER_13CLK         I2C_CR1_DNF_13CLK           /**< 滤除小于13个I2C_KCLK的噪声 */
#define I2C_DIGITALFILTER_14CLK         I2C_CR1_DNF_14CLK           /**< 滤除小于14个I2C_KCLK的噪声 */
#define I2C_DIGITALFILTER_15CLK         I2C_CR1_DNF_15CLK           /**< 滤除小于15个I2C_KCLK的噪声 */

/* 从模式应答配置 */
#define I2C_DATA_ACK                    (0x00000000U)               /**< 从模式应答开启 */
#define I2C_DATA_NACK                   I2C_CR2_NACK                /**< 从模式应答关闭 */

/* I2C控制模式 */
#define I2C_CONTROL_MULTI_BYTES         (0x00000000U)               /**< 多字节控制模式       */
#define I2C_CONTROL_SINGLE_BYTE         (I2C_CR1_SBC)               /**< 单字节控制模式       */

/* I2C中断源配置 */
#define I2C_INTERRUPT_ERR               I2C_CR1_ERRIE               /**< 错误中断：上溢、下溢错误                               */
#define I2C_INTERRUPT_BUF               I2C_CR1_BUFIE               /**< 缓冲器中断：接收数据寄存器非空、发送数据寄存器中断状态 */
#define I2C_INTERRUPT_EVT               I2C_CR1_EVTIE               /**< 事件中断：地址匹配、接收到NACK、接收到停止位           */
#define I2C_INTERRUPT_SI                I2C_CR1_SIIE                /**< 单字节状态中断： 单字节状态产生                        */

/* I2C状态标志位 */
#define I2C_FLAG_TXE                    I2C_ISR_TXE                 /**< 发送数据寄存器为空标志    */
#define I2C_FLAG_TXIS                   I2C_ISR_TXIS                /**< 发送中断状态标志          */
#define I2C_FLAG_RXNE                   I2C_ISR_RXNE                /**< 接收数据寄存器非空标志    */
#define I2C_FLAG_ADDR                   I2C_ISR_ADDR                /**< 地址匹配标志              */
#define I2C_FLAG_NACK                   I2C_ISR_NACKF               /**< 接收NACK标志              */
#define I2C_FLAG_STOP                   I2C_ISR_STOPF               /**< 停止位检测标志            */
#define I2C_FLAG_BERR                   I2C_ISR_BERR                /**< 总线错误标志              */
#define I2C_FLAG_OVR                    I2C_ISR_OVR                 /**< 溢出标志                  */
#define I2C_FLAG_BUSY                   I2C_ISR_BUSY                /**< 总线被占用标志            */
#define I2C_FLAG_DIR                    I2C_ISR_DIR                 /**< 数据传输方向标志          */
#define I2C_FLAG_GCALLADDR              I2C_ISR_GCALLADDR           /**< 广播呼叫地址匹配标志      */
#define I2C_FLAG_DUADDR                 I2C_ISR_DUADDR              /**< 指示地址1/地址2匹配标志   */
#define I2C_FLAG_SI                     I2C_ISR_SI                  /**< 单字节控制状态标志        */

/* I2C清除状态位 */
#define I2C_CLEAR_ADDR                  I2C_ICR_ADDRCF              /**< 清除地址匹配标志          */
#define I2C_CLEAR_NACK                  I2C_ICR_NACKCF              /**< 清除NACK标志              */
#define I2C_CLEAR_STOP                  I2C_ICR_STOPCF              /**< 清除停止位检测标志        */
#define I2C_CLEAR_BERR                  I2C_ICR_BERRCF              /**< 清除总线错误标志          */
#define I2C_CLEAR_OVR                   I2C_ICR_OVRCF               /**< 清除溢出标志              */
#define I2C_CLEAR_SI                    I2C_ICR_SICF                /**< 清除SI标志                */

/* I2C传输方向 */
#define I2C_DIR_RX                      (0x00000000U)               /**< I2C接收数据               */
#define I2C_DIR_TX                      I2C_ISR_DIR                 /**< I2C发送数据               */

/** 
* @} 
*/

/*-------------------------------------------functions------------------------------------------*/

/************************************************************************************************/
/**
* @defgroup I2C_External_Functions I2C External Functions
* @brief    I2C对外函数
* @{
*
*/
/************************************************************************************************/
/** 
* @brief  使能I2C接口
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_enable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_PE;
}

/** 
* @brief  禁止I2C接口
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_disable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_PE);
}

/** 
* @brief  配置数字滤波器
* @param  i2cx I2C外设
* @param  digital_filter 数字滤波器配置参数
*             @arg I2C_DIGITALFILTER_DISABLE: 禁止数字滤波器
*             @arg I2C_DIGITALFILTER_1CLK:    滤波脉宽小于1 * I2C_KCLK
*             @arg I2C_DIGITALFILTER_2CLK:    滤波脉宽小于2 * I2C_KCLK
*             @arg ...
*             @arg I2C_DIGITALFILTER_15CLK:   滤波脉宽小于15 * I2C_KCLK
* @note   滤波器配置只能在I2C禁止的状态下条件下有效
* @retval 无
*/
__STATIC_INLINE void std_i2c_digital_filter_config(I2C_t *i2cx, uint32_t digital_filter)
{
    MODIFY_REG(i2cx->CR1, I2C_CR1_DNF, digital_filter);
}

/** 
* @brief  I2C发送DMA请求使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_dma_tx_req_enable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_TXDMAEN;
}

/** 
* @brief  I2C发送DMA请求禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_dma_tx_req_disable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_TXDMAEN);
}

/** 
* @brief  I2C接收DMA请求使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_dma_rx_req_enable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_RXDMAEN;
}

/** 
* @brief  I2C接收DMA请求禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_dma_rx_req_disable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_RXDMAEN);
}

/** 
* @brief  I2C从模式时钟延长功能开启
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_clock_stretch_enable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_NOSTRETCH);
}

/** 
* @brief  I2C从模式时钟延长功能禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_clock_stretch_disable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_NOSTRETCH;
}

/** 
* @brief  I2C从模式字节控制使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_slave_bytes_control_enable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_SBC;
}

/** 
* @brief  I2C从模式字节控制禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_slave_bytes_control_disable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_SBC);
}

/** 
* @brief  I2C广播地址应答使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_general_call_address_enable(I2C_t *i2cx)
{
    i2cx->CR1 |= I2C_CR1_GCEN;
}

/** 
* @brief  I2C广播地址应答禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_general_call_address_disable(I2C_t *i2cx)
{
    i2cx->CR1 &= (~I2C_CR1_GCEN);
}

/** 
* @brief  设置I2C从模式地址1
* @param  i2cx I2C外设
* @param  dev_address1 I2C设备地址1（该变量的范围在0x0~0xFF之间）
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address1_config(I2C_t *i2cx, uint32_t dev_address1)
{
    MODIFY_REG(i2cx->ADDR1, I2C_ADDR1_ADDR1, dev_address1);
}

/** 
* @brief  I2C从模式地址1使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address1_enable(I2C_t *i2cx)
{
    i2cx->ADDR1 |= I2C_ADDR1_ADDR1EN;
}

/** 
* @brief  I2C从模式地址1禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address1_disable(I2C_t *i2cx)
{
    i2cx->ADDR1 &= (~I2C_ADDR1_ADDR1EN);
}

/** 
* @brief  设置I2C从模式地址2
* @param  i2cx I2C外设
* @param  dev_address2 I2C设备地址2（该变量的范围在0x0~0xFF之间）
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address2_config(I2C_t *i2cx, uint32_t dev_address2)
{
    MODIFY_REG(i2cx->ADDR2, I2C_ADDR2_ADDR2, dev_address2);
}

/** 
* @brief  I2C从模式地址2使能
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address2_enable(I2C_t *i2cx)
{
    i2cx->ADDR2 |= I2C_ADDR2_ADDR2EN;
}

/** 
* @brief  I2C从模式地址2禁止
* @param  i2cx I2C外设
* @retval 无
*/
__STATIC_INLINE void std_i2c_device_address2_disable(I2C_t *i2cx)
{
    i2cx->ADDR2 &= (~I2C_ADDR2_ADDR2EN);
}

/** 
* @brief  使能I2C中断
* @param  i2cx I2C外设
* @param  interrupt 使能I2C中断源选择
*             @arg I2C_INTERRUPT_ERR:  I2C错误中断
*             @arg I2C_INTERRUPT_BUF:  I2C缓冲器中断
*             @arg I2C_INTERRUPT_EVT:  I2C事件中断
*             @arg I2C_INTERRUPT_SI:   I2C单字节状态中断
* @retval 无
*/
__STATIC_INLINE void std_i2c_interrupt_enable(I2C_t *i2cx, uint32_t interrupt)
{
    i2cx->CR1 |= interrupt;
}

/** 
* @brief  禁止I2C中断
* @param  i2cx I2C外设
* @param  interrupt I2C中断选择
*             @arg I2C_INTERRUPT_ERR:  I2C错误中断
*             @arg I2C_INTERRUPT_BUF:  I2C缓冲器中断
*             @arg I2C_INTERRUPT_EVT:  I2C事件中断
*             @arg I2C_INTERRUPT_SI:   I2C单字节状态中断
* @retval 无
*/
__STATIC_INLINE void std_i2c_interrupt_disable(I2C_t *i2cx, uint32_t interrupt)
{
    i2cx->CR1 &= (~interrupt);
}

/** 
* @brief  获取I2C中断使能状态
* @param  i2cx I2C外设
* @param  interrupt I2C中断选择
*             @arg I2C_INTERRUPT_ERR:  I2C错误中断
*             @arg I2C_INTERRUPT_BUF:  I2C缓冲器中断
*             @arg I2C_INTERRUPT_EVT:  I2C事件中断
*             @arg I2C_INTERRUPT_SI:   I2C单字节状态中断
* @retval bool 返回选择的I2C中断使能状态
*             @arg true:  表示选择中断源使能
*             @arg false: 表示选择中断源未使能
*/
__STATIC_INLINE bool std_i2c_get_interrupt_enable(I2C_t *i2cx, uint32_t interrupt)
{
    return ((i2cx->CR1 & interrupt) == interrupt);
}

/** 
* @brief  获取I2C状态标志位
* @param  i2cx I2C外设
* @param  flag I2C状态标志位选择
*             @arg I2C_FLAG_TXE:      I2C发送数据寄存器为空
*             @arg I2C_FLAG_TXIS:     I2C发送中断状态
*             @arg I2C_FLAG_RXNE:     I2C接收数据寄存器非空
*             @arg ...
*             @arg I2C_FLAG_SI:       单字节控制状态标志标志
* @retval bool 返回选择的I2C状态标志位状态
*             @arg true:  状态标志位置起
*             @arg false: 状态标志位清零
*/
__STATIC_INLINE bool std_i2c_get_flag(I2C_t *i2cx, uint32_t flag)
{
    return ((i2cx->ISR & flag) == flag);
}

/** 
* @brief  清除I2C状态标志位
* @param  i2cx I2C外设
* @param  flag I2C状态标志位选择
*             @arg I2C_CLEAR_ADDR:     清除ADDR标志
*             @arg I2C_CLEAR_NACK:     清除NACKF标志
*             @arg ...
*             @arg I2C_CLEAR_SI:       清除SI标志
* @retval 无
*/
__STATIC_INLINE void std_i2c_clear_flag(I2C_t *i2cx, uint32_t flag)
{
    i2cx->ICR = flag;
}

/** 
* @brief  从模式下获取总线上匹配的从设备地址（地址1或地址2）
* @param  i2cx I2C外设
* @retval bool 返回匹配的地址是地址1或地址2
*             @arg true:  地址2匹配
*             @arg false: 地址1匹配
*/
__STATIC_INLINE bool std_i2c_get_matched_address(I2C_t *i2cx)
{
    return ((i2cx->ISR & I2C_ISR_DUADDR) == I2C_ISR_DUADDR);
}

/** 
* @brief  从模式下获取总线上广播地址是否匹配
* @param  i2cx I2C外设
* @retval bool 广播地址匹配状态
*             @arg true:  匹配
*             @arg false: 未匹配
*/
__STATIC_INLINE bool std_i2c_get_generall_call_match_status(I2C_t *i2cx)
{
    return ((i2cx->ISR & I2C_ISR_GCALLADDR) == I2C_ISR_GCALLADDR);
}

/** 
* @brief  配置从模式下地址匹配或接收下个数据时返回ACK或NACK应答信号
* @param  i2cx I2C外设
* @param  acknowledge 应答信号选择
*             @arg I2C_DATA_ACK:      返回ACK应答信号
*             @arg I2C_DATA_NACK:     返回NACK应答信号
* @retval 无
*/
__STATIC_INLINE void std_i2c_set_next_data_ack(I2C_t *i2cx, uint32_t acknowledge)
{
    MODIFY_REG(i2cx->CR2, I2C_CR2_NACK, acknowledge);
}

/** 
* @brief  读数据寄存器
* @param  i2cx I2C外设
* @retval uint8_t 数据寄存器中的值（该值范围为0x00~0xFF）
*/
__STATIC_INLINE uint8_t std_i2c_receive_byte(I2C_t *i2cx)
{
    return (uint8_t)(i2cx->RDR);
}

/** 
* @brief  写数据寄存器
* @param  i2cx I2C外设
* @param  send_data 写入I2C TDR寄存器中的值（该变量范围为0x00~0xFF）
* @retval 无
*/
__STATIC_INLINE void std_i2c_transmit_byte(I2C_t *i2cx, uint8_t send_data)
{
    i2cx->TDR = send_data;
}

/** 
* @brief  清除发送数据寄存器
* @retval 无
*/
__STATIC_INLINE void std_i2c_clear_tx_data(I2C_t *i2cx)
{
    i2cx->ISR = I2C_ISR_TXE;
}

/* I2C初始化相关函数 */
void std_i2c_deinit(I2C_t *i2cx);
void std_i2c_init(I2C_t *i2cx, std_i2c_init_t *i2c_init);

/* I2C结构体初始化相关函数 */
void std_i2c_struct_init(std_i2c_init_t *i2c_init);

/** 
* @} 
*/


#ifdef __cplusplus
}
#endif

/**
* @} 
*/  

/**
* @}
*/

#endif /* STD_I2C_H */
