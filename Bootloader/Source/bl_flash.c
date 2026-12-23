/************************************************************************************************/
/**
* @file               bl_flash.c
* @author             2088 Project
* @brief              Bootloader 的 Flash 操作与启动记录实现。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <string.h>
#include "bl_flash.h"
#include "bl_layout.h"
#include "std.h"

/*-------------------------------------------variables------------------------------------------*/
/* 记录结构布局不许变：check 固定是前 12 字节的 CRC32 */
typedef char bl_record_size_check[(sizeof(bl_record_t) == 16U) ? 1 : -1];

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  CRC32 单字节更新（多项式 0xEDB88320）
* @param  crc  当前 CRC（未取反）
* @param  data 输入字节
* @retval uint32_t 更新后的 CRC
*/
static uint32_t bl_crc32_update(uint32_t crc, uint8_t data)
{
    uint32_t bit;

    crc ^= (uint32_t)data;

    for (bit = 0U; bit < 8U; bit++)
    {
        if ((crc & 1UL) != 0UL)
        {
            crc = (crc >> 1) ^ 0xEDB88320UL;
        }
        else
        {
            crc >>= 1;
        }
    }

    return crc;
}

/**
* @brief  CRC32（多项式 0xEDB88320，初值/结果异或 0xFFFFFFFF）
* @param  data 数据
* @param  len  字节数
* @retval uint32_t CRC32
*/
uint32_t bl_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t i;

    for (i = 0U; i < len; i++)
    {
        crc = bl_crc32_update(crc, data[i]);
    }

    return crc ^ 0xFFFFFFFFUL;
}

/**
* @brief  解锁 Flash 并放开目标地址所在 8 KB 区的写保护
* @param  address    目标地址
* @param  wrp_backup 输出：原 WRP 寄存器值（关闭时恢复）
* @retval true=已解锁
*/
static bool bl_flash_open(uint32_t address, uint32_t *wrp_backup)
{
    uint32_t wrp_index;

    std_flash_clear_flag(FLASH_FLAG_EOP | FLASH_FLAG_WRPERR);
    std_flash_unlock();
    if (std_flash_get_lock_status())
    {
        return false;
    }

    *wrp_backup = std_flash_get_wrp();
    wrp_index = (address & (~FLASH_MEM_BASE)) / FLASH_SINGLE_WRP_SIZE;
    std_flash_set_wrp(*wrp_backup | (1UL << wrp_index));    /* WRP 位=1 表示不保护 */

    return true;
}

/**
* @brief  恢复 WRP 并重新上锁
* @param  wrp_backup 原 WRP 值
* @retval 无
*/
static void bl_flash_close(uint32_t wrp_backup)
{
    std_flash_set_wrp(wrp_backup);
    std_flash_lock();
}

/**
* @brief  写一个数据块（可选先擦除所在 Flash 页）
* @param  address     块起始地址
* @param  data        数据
* @param  len         字节数
* @param  erase_first true=先擦除块所在的 512 B Flash 页
* @retval BL_FLASH_OK / ERR_PARAM / ERR_ERASE / ERR_PROG / ERR_VERIFY
*/
bl_flash_err_t bl_flash_write_block(uint32_t address, const uint8_t *data, uint16_t len, bool erase_first)
{
    uint32_t wrp_backup;
    uint32_t page;
    uint32_t offset;
    uint32_t b;
    uint32_t word;
    bl_flash_err_t err = BL_FLASH_OK;

    if ((data == (const uint8_t *)0) || (len == 0U) || (len > BL_FLASH_PAGE_SIZE) ||
        (address < APP_BASE) || (address >= APP_END) ||
        ((address & 0x3UL) != 0UL) ||
        ((uint32_t)len > (APP_END - address)))
    {
        return BL_FLASH_ERR_PARAM;
    }

    if (!bl_flash_open(address, &wrp_backup))
    {
        return BL_FLASH_ERR_ERASE;
    }

    if (erase_first)
    {
        page = address & (~(BL_FLASH_PAGE_SIZE - 1UL));
        if (std_flash_page_erase(page) != STD_OK)
        {
            bl_flash_close(wrp_backup);
            return BL_FLASH_ERR_ERASE;
        }
    }

    for (offset = 0U; (offset < (uint32_t)len) && (err == BL_FLASH_OK); offset += 4U)
    {
        word = 0U;
        for (b = 0U; b < 4U; b++)
        {
            uint32_t v = ((offset + b) < (uint32_t)len) ? (uint32_t)data[offset + b] : 0xFFUL;
            word |= (v << (b * 8U));
        }

        if (std_flash_word_program(address + offset, word) != STD_OK)
        {
            err = BL_FLASH_ERR_PROG;
        }
    }

    bl_flash_close(wrp_backup);

    if (err != BL_FLASH_OK)
    {
        return err;
    }

    if (memcmp((const void *)address, (const void *)data, (uint32_t)len) != 0)
    {
        return BL_FLASH_ERR_VERIFY;
    }

    return BL_FLASH_OK;
}

/**
* @brief  检查应用区向量表是否合理
* @retval true=初始 SP 在 RAM 内且 4 字节对齐、复位向量在应用区内且为 Thumb 地址
*/
bool bl_flash_app_vectors_ok(void)
{
    uint32_t sp = *(volatile const uint32_t *)APP_BASE;
    uint32_t rv = *(volatile const uint32_t *)(APP_BASE + 4U);

    if ((sp < 0x20000000UL) || (sp > 0x20001800UL) || ((sp & 0x3UL) != 0UL))
    {
        return false;
    }
    if ((rv < (APP_BASE + 8UL)) || (rv >= APP_END) || ((rv & 0x1UL) == 0UL))
    {
        return false;
    }

    return true;
}

/**
* @brief  判断启动记录是否有效（magic/长度/check）
* @param  rec 记录
* @retval true=有效
*/
static bool bl_record_valid(const bl_record_t *rec)
{
    if (rec->magic != BL_RECORD_MAGIC)
    {
        return false;
    }
    if ((rec->length == 0U) || (rec->length > APP_SIZE))
    {
        return false;
    }

    return (bl_crc32((const uint8_t *)rec, 12U) == rec->check);
}

/**
* @brief  判断启动记录页是否为空白（前 16 字节全 0xFF）
* @retval true=空白
*/
static bool bl_record_blank(void)
{
    const uint8_t *p = (const uint8_t *)BL_RECORD_BASE;
    uint32_t i;

    for (i = 0U; i < (uint32_t)sizeof(bl_record_t); i++)
    {
        if (p[i] != 0xFFU)
        {
            return false;
        }
    }

    return true;
}

/**
* @brief  擦除并写入启动记录页，回读校验
* @param  rec 待写记录（check 必须已算好）
* @retval true=写入并校验成功
*/
static bool bl_record_write(const bl_record_t *rec)
{
    const uint32_t *words = (const uint32_t *)rec;
    uint32_t wrp_backup;
    uint32_t i;
    bool ok = true;

    if (!bl_flash_open(BL_RECORD_BASE, &wrp_backup))
    {
        return false;
    }

    if (std_flash_page_erase(BL_RECORD_BASE) != STD_OK)
    {
        bl_flash_close(wrp_backup);
        return false;
    }

    for (i = 0U; (i < (uint32_t)(sizeof(bl_record_t) / sizeof(uint32_t))) && ok; i++)
    {
        if (std_flash_word_program(BL_RECORD_BASE + (i * 4U), words[i]) != STD_OK)
        {
            ok = false;
        }
    }

    bl_flash_close(wrp_backup);

    if (!ok)
    {
        return false;
    }

    return (memcmp((const void *)BL_RECORD_BASE, (const void *)rec, sizeof(bl_record_t)) == 0);
}

/**
* @brief  "首次烧录采纳"：按应用区最后一个非空页算出长度与 CRC32 并写记录
* @param  out 输出记录
* @retval true=已采纳并写入记录
* @note   仅在记录页整页空白时调用，前提是向量表合理。
*/
static bool bl_app_adopt(bl_record_t *out)
{
    uint32_t top;
    uint32_t len;

    if (!bl_flash_app_vectors_ok())
    {
        return false;
    }

    top = APP_END;
    while (top > APP_BASE)
    {
        const uint32_t *p = (const uint32_t *)(top - BL_FLASH_PAGE_SIZE);
        uint32_t i;
        bool blank = true;

        for (i = 0U; i < (BL_FLASH_PAGE_SIZE / sizeof(uint32_t)); i++)
        {
            if (p[i] != 0xFFFFFFFFUL)
            {
                blank = false;
                break;
            }
        }
        if (!blank)
        {
            break;
        }
        top -= BL_FLASH_PAGE_SIZE;
    }

    if (top <= APP_BASE)
    {
        return false;                                           /* 应用区全空 */
    }

    len = top - APP_BASE;
    out->magic = BL_RECORD_MAGIC;
    out->length = len;
    out->crc32 = bl_crc32((const uint8_t *)APP_BASE, len);
    out->check = bl_crc32((const uint8_t *)out, 12U);

    return bl_record_write(out);
}

/**
* @brief  提交升级：写入启动记录
* @param  length 镜像字节数
* @param  crc32  镜像 CRC32
* @retval true=记录已写入并回读一致
*/
bool bl_flash_commit(uint32_t length, uint32_t crc32)
{
    bl_record_t rec;

    if ((length == 0U) || (length > APP_SIZE))
    {
        return false;
    }

    rec.magic = BL_RECORD_MAGIC;
    rec.length = length;
    rec.crc32 = crc32;
    rec.check = bl_crc32((const uint8_t *)&rec, 12U);

    return bl_record_write(&rec);
}

/**
* @brief  应用镜像是否完整有效（记录有效 + 向量表合理 + CRC32 相符）
* @retval true=可启动
* @note   只读校验，不写 Flash，不做“首次烧录采纳”。
*/
bool bl_flash_app_valid(void)
{
    bl_record_t rec;

    memcpy(&rec, (const void *)BL_RECORD_BASE, sizeof(rec));
    if (!bl_record_valid(&rec))
    {
        return false;
    }
    if (!bl_flash_app_vectors_ok())
    {
        return false;
    }

    return (bl_crc32((const uint8_t *)APP_BASE, rec.length) == rec.crc32);
}

/**
* @brief  上电启动判定
* @param  record 输出记录（可为 NULL）
* @retval BL_APPLICATION_READY / BL_APPLICATION_NONE
*/
bl_boot_state_t bl_boot_check(bl_record_t *record)
{
    bl_record_t rec;

    memcpy(&rec, (const void *)BL_RECORD_BASE, sizeof(rec));

    if (!bl_record_valid(&rec))
    {
        if (bl_record_blank() && bl_app_adopt(&rec))
        {
            if (record != (bl_record_t *)0)
            {
                *record = rec;
            }
            return BL_APPLICATION_READY;
        }
        return BL_APPLICATION_NONE;
    }

    if (!bl_flash_app_valid())
    {
        return BL_APPLICATION_NONE;
    }

    if (record != (bl_record_t *)0)
    {
        *record = rec;
    }

    return BL_APPLICATION_READY;
}

/**
* @brief  置 WRP bit0：保护 Bootloader 区（代码 + 启动记录）
* @retval 无
*/
void bl_flash_protect_bootloader(void)
{
    uint32_t wrp;

    std_flash_clear_flag(FLASH_FLAG_EOP | FLASH_FLAG_WRPERR);
    std_flash_unlock();
    if (!std_flash_get_lock_status())
    {
        wrp = std_flash_get_wrp();
        std_flash_set_wrp(wrp & (~1UL));                    /* WRP 位=0 表示保护 */
    }
    std_flash_lock();
}
