/************************************************************************************************/
/**
* @file               std_dbg.h
* @author             MCU Ecosystem Development Team
* @brief              DBG STD库驱动头文件。
*                     提供DBG相关的STD库操作函数声明、数据类型以及常量的定义。                         
*
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef STD_DBG_H
#define STD_DBG_H

/************************************************************************************************/
/**
* @addtogroup STD_Driver
* @{
*/

/**
* @defgroup DBG DBG
* @brief 调试接口的STD库驱动
* @{
*/
/************************************************************************************************/

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std_common.h" 

/*--------------------------------------------define--------------------------------------------*/

/************************************************************************************************/
/**
* @defgroup DBG_Constants DBG Constants 
* @brief  DBG常量定义及宏定义
* @{
*
*/
/************************************************************************************************/
/* 外设的计数控制选择 */
#define DBG_PERIPH_TIM1                DBG_APB_FZ2_TIM1_HOLD                /**< TIM1   计数控制位 */
#define DBG_PERIPH_TIM3                DBG_APB_FZ1_TIM3_HOLD                /**< TIM3   计数控制位 */
#define DBG_PERIPH_TIM8                DBG_APB_FZ1_TIM8_HOLD                /**< TIM8   计数控制位 */
#define DBG_PERIPH_RTC                 DBG_APB_FZ1_RTC_HOLD                 /**< RTC    计数控制位 */
#define DBG_PERIPH_IWDG                DBG_APB_FZ1_IWDG_HOLD                /**< IWDG   计数控制位 */
#define DBG_PERIPH_LPTIM1              DBG_APB_FZ1_LPTIM1_HOLD              /**< LPTIM1 计数控制位 */


/**
* @}
*/

/*------------------------------------functions-------------------------------------------------*/
/************************************************************************************************/
/**
* @defgroup DBG_External_Functions DBG External Functions
* @brief    DBG对外函数
* @{
*
*/
/************************************************************************************************/
/**
* @brief  使能Stop模式调试功能
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_stop_enable(void)
{
    DBG->CR |= DBG_CR_DBG_STOP;
}

/**
* @brief  禁止Stop模式调试功能
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_stop_disable(void)
{
    DBG->CR &= (~DBG_CR_DBG_STOP);
}

/**
* @brief  内核停止时APB外设1停止计数
* @param  periph_hold 指定停止APB外设1的计数控制
*             @arg DBG_PERIPH_TIM3
*             @arg DBG_PERIPH_TIM8
*             @arg DBG_PERIPH_RTC
*             @arg DBG_PERIPH_IWDG
*             @arg DBG_PERIPH_LPTIM1
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_apb1_hold_enable(uint32_t periph_hold)
{
    DBG->APB_FZ1 |= periph_hold;
}

/**
* @brief  内核停止时APB外设1正常计数
* @param  periph_hold 指定正常APB外设1的计数控制
*             @arg DBG_PERIPH_TIM3
*             @arg DBG_PERIPH_TIM8
*             @arg DBG_PERIPH_RTC
*             @arg DBG_PERIPH_IWDG
*             @arg DBG_PERIPH_LPTIM1
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_apb1_hold_disable(uint32_t periph_hold)
{
    DBG->APB_FZ1 &= (~periph_hold);
}

/**
* @brief  内核停止时APB外设2停止计数
* @param  periph_hold 指定停止APB外设2的计数控制
*             @arg DBG_PERIPH_TIM1
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_apb2_hold_enable(uint32_t periph_hold)
{
    DBG->APB_FZ2 |= periph_hold;
}

/**
* @brief  内核停止时APB外设2正常计数
* @param  periph_hold 指定正常APB外设2的计数控制
*             @arg DBG_PERIPH_TIM1
* @note   只能通过POR复位
* @retval 无
*/
__STATIC_INLINE void std_dbg_apb2_hold_disable(uint32_t periph_hold)
{
    DBG->APB_FZ2 &= (~periph_hold);
}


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
#endif /* STD_DBG_H */
