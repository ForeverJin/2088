/************************************************************************************************/
/**
* @file               std_crc.c
* @author             MCU Ecosystem Development Team
* @brief              CRC STD库驱动。
*                     实现CRC初始化配置等功能API。
*                           
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/************************************************************************************************/
/**
* @addtogroup STD_Driver
* @{
*/

/**
* @addtogroup CRC
* @{
*
*/
/************************************************************************************************/


/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

#ifdef STD_CRC_PERIPHERAL_USED

/*-------------------------------------------functions------------------------------------------*/

/************************************************************************************************/
/**
* @addtogroup CRC_External_Functions 
* @{
*
*/
/************************************************************************************************/
/**
* @brief  CRC初始化
* @param  crc_init_param CRC的配置信息     
* @retval 无
*/
void std_crc_init(std_crc_init_t *crc_init_param)
{
    /* 设置输入输出反转 */
    MODIFY_REG(CRC->CSR,
              (CRC_CSR_DATA_REV | CRC_CSR_OUT_XOR),
              (crc_init_param->data_rev | crc_init_param->out_xor));
    
    /* 设置初始值 */
    if (crc_init_param->set_iv_flag == CRC_USE_INIT_VALUE)
    {
        std_crc_set_init_value(crc_init_param->init_value);        
    }
    else
    {
        std_crc_set_init_value_invert(crc_init_param->init_value);
    }   
}

/**
* @brief  CRC去初始化
* @retval 无
*/
void std_crc_deinit(void)
{
    /* 复位CRC */
    std_rcc_ahb_reset(RCC_PERIPH_RESET_CRC); 
    
    /* 关闭CRC时钟 */
    std_rcc_ahb_clk_disable(RCC_PERIPH_CLK_CRC);
    
}

/**
* @brief  设置CRC结构体为默认值
* @param  crc_init_struct CRC的配置信息    
* @retval 无
*/
void std_crc_struct_init(std_crc_init_t *crc_init_struct)
{
    crc_init_struct->data_rev = CRC_DATA_REVERSE;
    crc_init_struct->out_xor = CRC_XOR_VALUE_FF;
    crc_init_struct->init_value = CRC_DEFAULT_INIT_VALUE;
    crc_init_struct->set_iv_flag = CRC_USE_INIT_VALUE;       
}


/**
* @brief  将CRC初始值反转后写入寄存器
* @param  init_value 自定义初始值
* @retval 无
*/
void std_crc_set_init_value_invert(uint32_t init_value)
{
    uint32_t index, temp; 
    uint32_t result = 0;
    
    /* 初始值按位反转 */
    for (index = 0U; index < 2; index++)
    {
        temp = (init_value >> (8U * index));
        temp = (((temp & 0x55) << 1) | ((temp & 0xaa) >> 1));
        temp = (((temp & 0x33) << 2) | ((temp & 0xcc) >> 2));
        temp = (((temp & 0x0f) << 4) | ((temp & 0xf0) >> 4));
        result |= (temp << (8U * (1 - index)));
    }

    CRC->RDR = result;
}

/**
* @}
*/

#endif /* STD_CRC_PERIPHERAL_USED */

/** 
* @} 
*/

/** 
* @} 
*/
