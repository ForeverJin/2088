/************************************************************************************************/
/**
* @file               bl_flash.h
* @author             2088 Project
* @brief              Bootloader 的 Flash 操作与启动记录：应用区擦写、整镜像 CRC32、
*                     启动记录读写、"首次烧录采纳"与应用启动判定。
*
*                     启动记录（BL_RECORD_BASE 一页，16 B 结构）：
*                       magic  = BL_RECORD_MAGIC
*                       length = 镜像字节数（覆盖 APP_BASE 起 length 字节）
*                       crc32  = 该范围的 CRC32（与 zlib.crc32 / param.c 同多项式）
*                       check  = 前 12 字节的 CRC32（检测记录半写）
*                     写记录就是一次升级的提交点：写之前任何掉电都会让 CRC 对不上，
*                     上电留在升级模式；写成功后上电校验通过即跳转应用。
*
*                     "首次烧录采纳"：记录页整页空白（0xFF，例如 J-Link 刚烧了
*                     Bootloader + 应用）且应用区向量表合理时，按应用区最后一个非空页
*                     算出长度与 CRC32 并写入记录，这样直接烧两个 hex 也能启动。
*
**************************************************************************************************
* @attention
* Flash 解锁/写保护序列照 param.c：写目标页前把所在 8 KB 区的 WRP 位置 1（=不保护），
* 写完恢复原 WRP 并上锁。写保护位为 0 表示保护（FLASH_WRP_AREA_ALL=0x00）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_FLASH_H
#define BL_FLASH_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>

/*-------------------------------------------defines--------------------------------------------*/
#define BL_RECORD_MAGIC                 (0x314C4231UL)      /* 小端字节序为 "1BL1" */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  启动记录（固定 16 B，4 字节对齐）
*/
typedef struct
{
    uint32_t magic;                                     /**< BL_RECORD_MAGIC */
    uint32_t length;                                    /**< 镜像字节数 */
    uint32_t crc32;                                     /**< 镜像 CRC32 */
    uint32_t check;                                     /**< 前 12 字节的 CRC32 */
} bl_record_t;

/**
* @brief  Flash 操作错误码
*/
typedef enum
{
    BL_FLASH_OK = 0,
    BL_FLASH_ERR_PARAM,                                 /**< 地址/长度不合法 */
    BL_FLASH_ERR_ERASE,                                 /**< 解锁/擦除失败 */
    BL_FLASH_ERR_PROG,                                  /**< 字编程失败 */
    BL_FLASH_ERR_VERIFY                                 /**< 回读不一致 */
} bl_flash_err_t;

/**
* @brief  上电启动判定结果
*/
typedef enum
{
    BL_APPLICATION_READY = 0,                           /**< 应用可跳转 */
    BL_APPLICATION_NONE                                 /**< 无有效应用 → 留在升级模式 */
} bl_boot_state_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  CRC32（多项式 0xEDB88320，初值/结果异或 0xFFFFFFFF，与 zlib.crc32 一致）
* @param  data 数据
* @param  len  字节数
* @retval uint32_t CRC32
*/
uint32_t bl_crc32(const uint8_t *data, uint32_t len);

/**
* @brief  写一个数据块到应用区（协议 v2：≤128 B/块）
* @param  address     块起始地址（必须 4 字节对齐且在应用区内）
* @param  data        数据
* @param  len         字节数（1..128；非 4 倍数的尾巴按 0xFF 补齐编程）
* @param  erase_first true=先擦除块所在的 512 B Flash 页（每页的第一块传 true）
* @retval BL_FLASH_OK / ERR_PARAM / ERR_ERASE / ERR_PROG / ERR_VERIFY
* @note   擦除粒度是 512 B 页：一页的第一块擦页，同页后续块只编程（顺序块协议保证
*         同页先擦后写）；写前解锁并临时放开所在 WRP 区，写后回读校验（只比 len 字节）。
*/
bl_flash_err_t bl_flash_write_block(uint32_t address, const uint8_t *data, uint16_t len, bool erase_first);

/**
* @brief  检查应用区向量表是否合理（初始 SP 在 RAM 内、复位向量在应用区内且为 Thumb）
* @retval true=合理
*/
bool bl_flash_app_vectors_ok(void);

/**
* @brief  提交升级：写入启动记录（提交点）
* @param  length 镜像字节数
* @param  crc32  镜像 CRC32
* @retval true=记录已写入并回读一致
*/
bool bl_flash_commit(uint32_t length, uint32_t crc32);

/**
* @brief  应用镜像是否完整有效（记录有效 + 向量表合理 + CRC32 相符）
* @retval true=可启动
* @note   只读校验，不写 Flash，不做“首次烧录采纳”；
*         给升级模式的“指令入口空闲超时自动回应用”用。
*/
bool bl_flash_app_valid(void);

/**
* @brief  上电启动判定：记录有效且 CRC 相符 → READY；
*         记录页空白时尝试按应用区内容"采纳"（首次烧录用）；否则 NONE
* @param  record 有效/采纳成功时输出记录（可为 NULL）
* @retval BL_APPLICATION_READY / BL_APPLICATION_NONE
*/
bl_boot_state_t bl_boot_check(bl_record_t *record);

/**
* @brief  置 WRP bit0：保护 0x08000000 起 8 KB（Bootloader 代码 + 启动记录）
* @retval 无
* @note   跳转应用前调用；应用运行期间无法擦写 Bootloader 与启动记录。
*/
void bl_flash_protect_bootloader(void);

#ifdef __cplusplus
}
#endif

#endif /* BL_FLASH_H */
