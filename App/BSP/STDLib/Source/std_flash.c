/************************************************************************************************/
/**
* @file               std_flash.c
* @author             MCU Ecosystem Development Team
* @brief              FLASH STD库驱动。
*                     实现FLASH擦除、编程API。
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
* @addtogroup FLASH 
* @{
*
*/
/************************************************************************************************/


/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

#ifdef STD_FLASH_PERIPHERAL_USED

/*-------------------------------------------functions------------------------------------------*/

/************************************************************************************************/
/**
* @addtogroup FLASH_External_Functions 
* @{
*
*/
/************************************************************************************************/ 
/**
* @brief  Flash页擦除
* @param  address 擦除地址
* @retval std_status_t API执行结果
*/
std_status_t std_flash_page_erase(uint32_t address)
{
    return std_flash_erase(FLASH_ERASE_PAGE, address);
}


/** 
* @brief  FLASH批量擦除
* @retval std_status_t API执行结果
*/
std_status_t std_flash_mass_erase(void)
{
    return std_flash_erase(FLASH_ERASE_MASS, FLASH_MEM_BASE);
}


/**
* @brief  Flash擦除
* @param  mode 擦除模式
*             @arg FLASH_ERASE_PAGE
*             @arg FLASH_ERASE_MASS
* @param  address 擦除地址
* @note   user flash区擦除时，需先调std_flash_unlock()，解锁flash
* @note   Option Byte区擦除时：
*         - 需先调用std_flash_unlock()，再调用std_flash_opt_unlock()，解锁选项字节
*         - 传入的擦除模式参数为FLASH_ERASE_PAGE
* @retval std_status_t API执行结果
*/
std_status_t std_flash_erase(uint32_t mode, uint32_t address)
{
    std_status_t status;
    uint32_t wait_time = FLASH_WAIT_PAGE_ERASE;
    
    /* 检查Flash上一次操作忙状态、错误标志 */
    status = std_flash_wait_for_last_operation(FLASH_WAIT_MAX);
    
    if (status == STD_OK)
    {
        if (mode == FLASH_ERASE_MASS)
        {
            wait_time = FLASH_WAIT_MASS_ERASE;
        }
        
        /* 设置擦除模式 */
        std_flash_set_operate_mode(mode);
        
        /* 执行擦除 */
        *(uint32_t *)address = 0xFFFFFFFF;
        
        /* 查询当前Flash忙状态及错误状态，等待擦除完成 */
        status = std_flash_wait_for_last_operation(wait_time);
        
        /* 退出擦除模式 */
        std_flash_set_operate_mode(FLASH_OPERATE_DISABLE);
    }
    
    return (status);
}


/**
* @brief  Flash区字编程
* @param  address   编程地址
* @param  prog_data 编程数据（4字节）
* @note   user flash区编程时，需先调std_flash_unlock()，解锁flash
* @note   Option Byte区字编程时，需先调用std_flash_unlock()，在调用std_flash_opt_unlock()，解锁选项字节
* @retval std_status_t API执行结果
*/
std_status_t std_flash_word_program(uint32_t address, uint32_t prog_data)
{
    std_status_t status;
    
    /* 检查Flash上一次操作忙状态、错误标志 */
    status = std_flash_wait_for_last_operation(FLASH_WAIT_MAX);
    
    if (status == STD_OK)
    {
        /* 进入编程模式 */
        std_flash_set_operate_mode(FLASH_PROGRAM);
        
        /* 向目标地址写入数据 */
        *(uint32_t *)address = prog_data;
        
        /* 查询当前Flash忙状态及错误状态，等待编程完成 */
        status = std_flash_wait_for_last_operation(FLASH_WAIT_PROGRAM);
        
        /* 退出编程模式 */
        std_flash_set_operate_mode(FLASH_OPERATE_DISABLE);
    }
    
    return (status);
}


/**
* @brief  选项字节配置更新
* @param  flash_option_config 选项字节配置结构体
* @note   选项字节更新过程中产生断电或复位会导致数据写入异常，从而加载非预期值，调用该函数时需注意该风险
* @note   本函数基于出厂默认值，根据传入的参数配置进行选项字节更新
* @note   Option Bytes区配置更新时，需先调用std_flash_unlock()，再调用std_flash_opt_unlock()，解锁选项字节
* @retval std_status_t API执行结果
*/
std_status_t std_flash_option_bytes_config(std_flash_option_config_t *flash_option_config)
{
    uint32_t opt_value[FLASH_OB_NUM], index;
    uint32_t *opt_pointer;
    std_status_t status = STD_OK;
    
    /* 选项字节出厂默认值 */
    opt_value[0] = FLASH_OB1_DEFULT_VALUE;
    opt_value[1] = FLASH_OB2_DEFULT_VALUE;
    
    /* 根据选项字节配置开关更新对应选项字节 */
    
    /* 更新PVD相关配置 */
    if((flash_option_config->config_select & FLASH_OB_CONFIG_PVD) == FLASH_OB_CONFIG_PVD) 
    {
        opt_value[0] &= ~(FLASH_PVD_EN_MASK | FLASH_PVD_LEVEL_MASK);
        opt_value[0] |= (flash_option_config->pvd_enable | flash_option_config->pvd_level);
    }
    
    /* 更新启动配置相关配置 */
    if((flash_option_config->config_select & FLASH_OB_CONFIG_BOOT) == FLASH_OB_CONFIG_BOOT)
    {
        opt_value[1] &= ~(FLASH_BOOT_SEL_MASK | FLASH_BOOT0_SW_MASK);
        opt_value[1] |= flash_option_config->boot_config;
    }
    
    /* 更新IWDG低功耗计数配置 */
    if((flash_option_config->config_select & FLASH_OB_CONFIG_IWDG_STOP) == FLASH_OB_CONFIG_IWDG_STOP)
    {
        opt_value[1] &= ~(FLASH_IWDG_STOP_MASK);
        opt_value[1] |= flash_option_config->iwdg_stop;
    }
    
    /* 更新RDP配置 */
    if((flash_option_config->config_select & FLASH_OB_CONFIG_RDP) == FLASH_OB_CONFIG_RDP)
    {
        opt_value[0] &= ~FLASH_OB_CONFIG_RDP_MASK;
        
        if(flash_option_config->rdp_level == FLASH_RDP_LEVEL_2)
        {
            opt_value[0] |= FLASH_OB_CONFIG_RDP_RDP2;
        }
        else if(flash_option_config->rdp_level == FLASH_RDP_LEVEL_0)
        {
            opt_value[0] |= FLASH_OB_CONFIG_RDP_RDP0;
        }
        else
        {
            opt_value[0] |= FLASH_OB_CONFIG_RDP_RDP1;
        }
    }
    
    /* 计算选项字节高位反码 */
    for(index = 0; index < FLASH_OB_NUM; index++)
    {
        opt_value[index] = FLASH_OB_DATA_CALCULATE(opt_value[index]);
    }
    
    /* 选项字节擦除 */
    if (STD_OK != std_flash_erase(FLASH_ERASE_PAGE, FLASH_OB_OPTR1_ADDR))
    {
        status = STD_ERR;
        return status;
    }
    
    /* 编程选项字节 */
    for(index = 0; index < FLASH_OB_NUM; index++)
    {
        if (STD_OK != std_flash_word_program((FLASH_OB_OPTR1_ADDR + (index << 2)), opt_value[index]))
        {
            status = STD_ERR;
            return status;
        }
    }
    
    /* 校验选项字节编程值 */
    opt_pointer = (uint32_t *)FLASH_OB_OPTR1_ADDR;
    for(index = 0; index < FLASH_OB_NUM; index++)
    {
        if (opt_pointer[index] != opt_value[index])
        {
            status = STD_ERR;
            return status;
        }
    }

    return status;
}


/**
* @brief  等待Flash操作完成，并查询错误标志
* @param  timeout 超时等待时间，单位:ms    
*             @arg FLASH_WAIT_PROGRAM
*             @arg FLASH_WAIT_PAGE_ERASE
*             @arg FLASH_WAIT_MASS_ERASE
* @retval std_status_t API执行结果
*/
std_status_t std_flash_wait_for_last_operation(uint32_t timeout)
{
    std_status_t status = STD_OK;
    uint32_t count;
    
    count = timeout * (SystemCoreClock / 1000U);
    
    /* 查询等待BSY标志被清除 */
    while (std_flash_get_flag(FLASH_FLAG_BSY))
    {
        if (count == 0U)
        {
            return STD_ERR_TIMEOUT;
        }
        count--;
    }
    
    /* 检查Flash错误标志 */
    if((FLASH->SR & FLASH_FLAG_WRPERR) != 0x00000000U)
    {
        status = STD_ERR; 
    }
    
    /* 清除Flash标志 */
    std_flash_clear_flag(FLASH_FLAG_WRPERR | FLASH_SR_EOP);
    
    return status;
}

/** 
* @} 
*/

#endif /* STD_FLASH_PERIPHERAL_USED */

/** 
* @} 
*/

/** 
* @} 
*/
