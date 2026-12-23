/************************************************************************************************/
/**
* @file               std_pmu.c
* @author             MCU Ecosystem Development Team
* @brief              PMU STD库驱动。
*                     实现PVD配置、低功耗模式进入等功能API。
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
* @addtogroup PMU 
* @{
*
*/
/************************************************************************************************/


/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

#ifdef STD_PMU_PERIPHERAL_USED


/*-------------------------------------------functions------------------------------------------*/
/************************************************************************************************/
/**
* @addtogroup PMU_External_Functions 
* @{
*
*/
/************************************************************************************************/ 
/**
* @brief  PMU去初始化
* @note   本函数初始化为默认值的内容如下：
*             VCORE_AON域写操作禁止；
*             PVD中断标志。
* @note   本函数不修改的内容如下：
*             BGR使能控制位；
*             PVD相关配置参数。
* @retval 无
*/
void std_pmu_reg_reset(void)
{
    PMU->CR1 &= (~PMU_CR1_VAON_WEN_MASK);  
    PMU->CLR = PMU_CLR_PVD_INTF_CLR;
}

/**
* @brief  配置PVD的监测源、报警阈值、工作模式等
* @param  pvd_init_param  PVD的配置信息     
* @note   PVD使能时，不允许更改PVD的配置，调用本函数前应保证PVD处于禁止状态
* @retval std_status_t 返回API执行结果
*/
void std_pmu_pvd_init(std_pvd_init_t *pvd_init_param)
{
    /* 清零PVD配置 */
    PMU->CR2 = 0U;
       
    /* 配置PVD监测阈值 */
    std_pmu_pvd_level_config(pvd_init_param->level);
              
    if (PVD_FILTER_TIME_ENABLE == pvd_init_param->filter_enable)
    {
        /* 配置PVD的数字滤波时钟源 */
        std_pmu_set_pvd_filter_clock(pvd_init_param->filter_clock);

        /* 配置PVD的数字滤波时间 */
        std_pmu_pvd_filter_config(pvd_init_param->filter_time);
        
        /* 使能PVD滤波 */
        std_pmu_pvd_filter_enable();
    }
   
    /* 配置有效信号边沿 */
    std_pmu_pvd_alarm_enable(pvd_init_param->alarm_type);  

    /* 配置PVD触发动作 */
    std_pmu_set_pvd_action(pvd_init_param->action);
}

/**
* @brief  设置PVD结构体为默认值
* @param  pvd_init_struct PVD的配置信息    
* @retval 无
*/
void std_pmu_struct_init(std_pvd_init_t *pvd_init_struct)
{
    pvd_init_struct->action         = PMU_PVD_ACTION_INTERRUPT;
    pvd_init_struct->level          = PMU_PVD_LEVEL_7;
    pvd_init_struct->alarm_type     = PMU_PVD_RISING;
    pvd_init_struct->filter_clock   = PVD_FILTER_CLK_SYSCLK;
    pvd_init_struct->filter_enable  = PVD_FILTER_TIME_DISABLE;
    pvd_init_struct->filter_time    = PVD_FILTER_TIME_2CLK;
}

/**
* @brief  进入sleep模式
* @param  mode_entry 进入低功耗模式的方式
*             @arg PMU_ENTRY_LOWPOWER_MODE_WFE
*             @arg PMU_ENTRY_LOWPOWER_MODE_WFI
* @retval 无
*/
void std_pmu_enter_sleep(uint32_t mode_entry)
{    
    /* 清除 SLEEPDEEP 标志 */
    SCB->SCR &= (~SCB_SCR_SLEEPDEEP_Msk); 
    
    /* 处理低功耗模式的进入方式*/
    if(PMU_ENTRY_LOWPOWER_MODE_WFI == mode_entry)
    {
        __WFI();
    }
    else
    {
        /* 先生成一个事件，通过WFE清除事件，重新调用WFE进入低功耗模式*/
        __SEV();
        __WFE();
        __WFE();
    }
}

/**
* @brief  进入stop模式
* @param  mode_entry 进入低功耗模式的方式
*             @arg PMU_ENTRY_LOWPOWER_MODE_WFE
*             @arg PMU_ENTRY_LOWPOWER_MODE_WFI
* @retval 无
*/
void std_pmu_enter_stop(uint32_t mode_entry)
{       
    /* 置位SLEEPDEEP标志 */
    SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;   
    
     /* 处理低功耗模式的进入方式*/
    if(PMU_ENTRY_LOWPOWER_MODE_WFI == mode_entry)
    {
        __WFI();
    }
    else
    {
        /* 先生成一个事件，通过WFE清除事件，重新调用WFE进入低功耗模式*/
        __SEV();
        __WFE();
        __WFE();
    }   
    
    /* 还原SLEEPDEEP标志 */
    SCB->SCR &= (~SCB_SCR_SLEEPDEEP_Msk);
}

/** 
* @} 
*/

#endif /* STD_PMU_PERIPHERAL_USED */

/** 
* @} 
*/

/** 
* @} 
*/

