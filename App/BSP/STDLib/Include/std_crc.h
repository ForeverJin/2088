/************************************************************************************************/
/**
* @file               std_crc.h
* @author             MCU Ecosystem Development Team
* @brief              CRC STD库驱动头文件。
*                     提供CRC相关的STD库操作函数声明、数据类型以及常量的定义。                         
*                     
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef STD_CRC_H
#define STD_CRC_H

/************************************************************************************************/
/** 
* @addtogroup STD_Driver
* @{
*/

/**
* @defgroup CRC CRC
* @brief 循环冗余校验的STD库驱动
* @{
*/
/************************************************************************************************/



#ifdef __cplusplus
 extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std_common.h"

/*-----------------------------------------type define------------------------------------------*/
/************************************************************************************************/
/**
* @defgroup CRC_Types  CRC Types 
* @brief    CRC数据类型定义
* @{
*/
/************************************************************************************************/
     
/**
* @brief  CRC参数配置结构体定义
*/
typedef struct
{
    uint32_t                data_rev;        /**< 输入输出数据反转选择
                                                      @arg CRC_DATA_NOT_REVERSE
                                                      @arg CRC_DATA_REVERSE                            */
                                                      
    uint32_t                out_xor;         /**< 输出结果异或选择
                                                      @arg CRC_XOR_VALUE_00   
                                                      @arg CRC_XOR_VALUE_FF                            */

    uint32_t                set_iv_flag;     /**< 初始值重置标志
                                                      @arg CRC_USE_INIT_VALUE_INVERT  初始值进行反转
                                                      @arg CRC_USE_INIT_VALUE         初始值不进行反转 */
                                                      
    uint32_t                init_value;      /**< 初始值                                               */

} std_crc_init_t;

/**
* @}
*/

/*--------------------------------------------define--------------------------------------------*/

/************************************************************************************************/
/**
* @defgroup CRC_Constants CRC Constants 
* @brief    CRC常量定义及宏定义
* @{
*
*/
/************************************************************************************************/
/* CRC输入输出反转选择 */
#define CRC_DATA_NOT_REVERSE                  (0x00000000U)            /**< 输入输出不反转   */
#define CRC_DATA_REVERSE                      CRC_CSR_DATA_REV         /**< 输入输出反转     */

/* CRC输出结果异或选择 */
#define CRC_XOR_VALUE_00                      (0x00000000U)            /**< 输出结果与0x0000异或 */
#define CRC_XOR_VALUE_FF                      CRC_CSR_OUT_XOR          /**< 输出结果与0xFFFF异或 */

/* CRC默认初始值 */
#define CRC_DEFAULT_INIT_VALUE                (0x0000FFFFU)            /**< CRC默认初始值    */

/* CRC初始值标志 */
#define CRC_USE_INIT_VALUE_INVERT             (0x00000000U)            /**< 初始值进行反转   */
#define CRC_USE_INIT_VALUE                    (0x00000001U)            /**< 初始值不进行反转 */

/** 
* @} 
*/

/*-------------------------------------------functions------------------------------------------*/

/************************************************************************************************/
/**
* @defgroup CRC_External_Functions CRC External Functions
* @brief    CRC对外函数
* @{
*
*/
/************************************************************************************************/
/** 
* @brief  选择CRC输入输出数据反转方式
* @param  data_rev  输入输出数据反转选择
*             @arg CRC_DATA_NOT_REVERSE：输入输出数据不反转
*             @arg CRC_DATA_REVERSE：输入输出数据反转
* @retval 无
*/
__STATIC_INLINE void std_crc_set_data_reverse(uint32_t data_rev)
{
    MODIFY_REG(CRC->CSR, CRC_CSR_DATA_REV, data_rev);
}

/** 
* @brief  获取CRC输入输出数据反转方式
* @retval uint32_t  输入输出数据反转选择
*             @arg CRC_DATA_NOT_REVERSE：输入输出数据不反转
*             @arg CRC_DATA_REVERSE：输入输出数据反转
*/
__STATIC_INLINE uint32_t std_crc_get_data_reverse(void)
{
    return (CRC->CSR & CRC_CSR_DATA_REV);
}

/** 
* @brief  选择CRC输出结果异或方式
* @param  out_xor  输出结果异或选择
*             @arg CRC_XOR_VALUE_00：输出结果与0x0000异或
*             @arg CRC_XOR_VALUE_FF：输出结果与0xFFFF异或
* @retval 无
*/
__STATIC_INLINE void std_crc_set_output_xor_value(uint32_t out_xor)
{
    MODIFY_REG(CRC->CSR, CRC_CSR_OUT_XOR, out_xor);
}

/** 
* @brief  获取CRC输出结果异或方式
* @retval out_xor  输出结果异或选择
*             @arg CRC_XOR_VALUE_00：输出结果与0x0000异或
*             @arg CRC_XOR_VALUE_FF：输出结果与0xFFFF异或
*/
__STATIC_INLINE uint32_t std_crc_get_output_xor_value(void)
{
    return (CRC->CSR & CRC_CSR_OUT_XOR);
}

/**
* @brief  将CRC初始值未进行反转直接写入寄存器
* @param  init_value CRC的初始值
* @retval 无
*/
__STATIC_INLINE void std_crc_set_init_value(uint32_t init_value)
{
    CRC->RDR = init_value;
}

/**
* @brief  读取CRC计算结果
* @retval uint32_t CRC计算结果
*/
__STATIC_INLINE uint32_t std_crc_get_value(void)
{
    return(CRC->RDR);
}

/**
* @brief  向数据寄存器中写入输入的1字节数据
* @param  input_data 要进行CRC计算的原始数据
* @retval 无
*/
__STATIC_INLINE void std_crc_set_byte(uint8_t input_data)
{
    CRC->DR = (uint32_t)input_data;
}


void std_crc_deinit(void);
void std_crc_init(std_crc_init_t *crc_init_param);
void std_crc_struct_init(std_crc_init_t *crc_init_struct);
void std_crc_set_init_value_invert(uint32_t init_value);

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

#endif /* STD_CRC_H */
