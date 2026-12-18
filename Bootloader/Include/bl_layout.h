/************************************************************************************************/
/**
* @file               bl_layout.h
* @author             2088 Project
* @brief              Flash 分区表：Bootloader、启动记录、应用、参数区的地址与大小。
*
*                     这是 Bootloader 与应用之间“东西放在哪”的唯一来源。
*                     分区变了要同步三处工程设置，否则镜像会越界：
*                       - Bootloader：Bootloader/MDK/2088BL.uvprojx 的 IROM = BL_CODE_SIZE
*                       - 应用：App/MDK/2088.uvprojx 与 eide/.eide/eide.yml、App/MDK/.eide/eide.yml
*                         的 IROM 起始 = APP_BASE，大小 = APP_SIZE
*
*                     分区（CIU32F032x8，64 KB Flash，页 512 B）：
*
*                       0x08000000  Bootloader 代码       7.5 KB
*                       0x08001E00  启动记录              512 B（1 页）
*                       0x08002000  应用                  55 KB
*                       0x0800FC00  参数槽 A / B          1 KB（param.c，地址不变）
*                       0x08010000  结束
*
*                     WRP 一位管 8 KB：bit0 正好覆盖 0x08000000 起的 8 KB，
*                     Bootloader 跳转前置上它，应用运行期间代码和启动记录都写不了。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_LAYOUT_H
#define BL_LAYOUT_H

#ifdef __cplusplus
extern "C" {
#endif

/*-------------------------------------------defines--------------------------------------------*/
/* Flash 总容量与页大小（页是擦除的最小单位，页内只能按字编程） */
#define BL_FLASH_BASE                   (0x08000000UL)
#define BL_FLASH_TOTAL_SIZE             (0x10000UL)          /* 64 KB */
#define BL_FLASH_PAGE_SIZE              (0x200UL)            /* 512 B */

/* Bootloader 代码区：复位入口在 BL_FLASH_BASE，镜像不得超过 BL_CODE_SIZE */
#define BL_CODE_BASE                    (0x08000000UL)
#define BL_CODE_SIZE                    (0x1E00UL)           /* 7.5 KB */

/* 启动记录：一页，保存镜像长度与 CRC32；写它就是一次升级的提交点 */
#define BL_RECORD_BASE                  (0x08001E00UL)
#define BL_RECORD_SIZE                  (BL_FLASH_PAGE_SIZE)

/* 应用区：向量表必须在 APP_BASE（VTOR 重定位由 SystemInit 完成，要求 256 B 对齐） */
#define APP_BASE                        (0x08002000UL)
#define APP_SIZE                        (0xDC00UL)           /* 55 KB */
#define APP_END                         (APP_BASE + APP_SIZE) /* = 0x0800FC00，第一个不能给应用的地址 */

/* 参数区：地址以 param.h 的 PARAM_FLASH_BASE 为准，这里只用于分区自检和越界判断 */
#define BL_PARAM_BASE                   (0x0800FC00UL)
#define BL_PARAM_SIZE                   (0x400UL)            /* 参数槽 A/B 各一页 */

/* RAM 握手字（应用 → Bootloader 的单向请求）：应用要进升级模式时往 BL_HANDSHAKE_ADDR
 * 写 {BL_HANDSHAKE_MAGIC, ~BL_HANDSHAKE_MAGIC} 再软件复位（NVIC_SystemReset）。
 * Bootloader 上电读到它且复位原因为软件复位 → 直接进升级模式（读后总是清零）。
 * 占用 6 KB RAM 的最后 8 字节：应用工程 IRAM 大小已缩到 0x17F8 把这段留空。 */
#define BL_RAM_BASE                     (0x20000000UL)
#define BL_RAM_SIZE                     (0x1800UL)           /* 6 KB */
#define BL_HANDSHAKE_ADDR               (BL_RAM_BASE + BL_RAM_SIZE - 8UL)
#define BL_HANDSHAKE_MAGIC              (0x5AA5C0DEUL)

/*-----------------------------------------type define------------------------------------------*/
/* 分区自检：任何一条不成立都编译失败。改分区时先让这里通过，再同步工程设置。 */
typedef char bl_layout_check_wrp_block[((BL_RECORD_BASE + BL_RECORD_SIZE) - BL_CODE_BASE) == 0x2000UL ? 1 : -1]; /* BL 区 = 8 KB WRP 粒度 */
typedef char bl_layout_check_record_border[BL_RECORD_BASE == (BL_CODE_BASE + BL_CODE_SIZE) ? 1 : -1];
typedef char bl_layout_check_app_start[APP_BASE == (BL_RECORD_BASE + BL_RECORD_SIZE) ? 1 : -1];
typedef char bl_layout_check_vtor_align[(APP_BASE % 256UL) == 0UL ? 1 : -1];                         /* VTOR 要求 256 B 对齐 */
typedef char bl_layout_check_page_align[(APP_BASE % BL_FLASH_PAGE_SIZE) == 0UL ? 1 : -1];
typedef char bl_layout_check_param_border[APP_END == BL_PARAM_BASE ? 1 : -1];
typedef char bl_layout_check_flash_end[(BL_PARAM_BASE + BL_PARAM_SIZE) == (BL_FLASH_BASE + BL_FLASH_TOTAL_SIZE) ? 1 : -1];
typedef char bl_layout_check_handshake_ram_end[(BL_HANDSHAKE_ADDR + 8UL) == (BL_RAM_BASE + BL_RAM_SIZE) ? 1 : -1];

#ifdef __cplusplus
}
#endif

#endif /* BL_LAYOUT_H */
