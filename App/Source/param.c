/************************************************************************************************/
/**
* @file               param.c
* @author             2088 Project
* @brief              产品参数（P1～P18）默认值与 Flash 持久化实现。
*                     A/B 双槽轮换 + 递增序号 + CRC32，保证擦写过程中掉电仍能恢复到上一版参数。
*
**************************************************************************************************
* @attention
* 写入流程（param_save）：
*   1. 选择非活动槽（活动槽为 A 时写 B，反之写 A；首次写 A）；
*   2. 解锁 Flash 控制寄存器与目标页所在的 WRP 位；
*   3. 擦除整页（512 B），按 32 位字写入 172 B 记录；
*   4. 回读整条记录比对，成功后更新 RAM 中的活动槽与序号；
*   5. 恢复原 WRP 值并重新上锁。
* 任一步失败都保留旧槽，下一次上电仍能加载旧参数；写入失败不会破坏旧记录。
*
* 掉电保护边界：若在新槽擦除/编程过程中掉电，新槽校验失败，上电自动回退到旧槽。
* 若旧槽本身也已损坏，则回落默认值并重写。
*
* 版本迁移：加载时识别 v1（17 个 int32，数据 68 B、记录 84 B）、v2（追加三点标定字段，
* 数据 92 B、记录 108 B）与 v3（追加 zero_offset，数据 96 B、记录 112 B）。旧布局按旧长度
* 校验 CRC，字段原样搬入新结构，新增字段清零，随后 param_init() 自动 param_save() 改写成
* v4，因此固件升级不会丢失 P1~P18、三点标定与零点。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <string.h>
#include "param.h"

/*-------------------------------------------defines--------------------------------------------*/
#define PARAM_MAGIC                     (0x44505331UL)   /* "DPS1"：D-P-S + 布局版本1 */
#define PARAM_VERSION                   (0x0004U)        /* 参数布局版本，字段变化必须递增 */
#define PARAM_SLOT_NONE                 (0x00000000UL)  /* 尚未从 Flash 加载到记录 */

/* v1 布局：17 个 int32 参数（P1~P18，不含 P8），数据 68 B、整条记录 84 B。
 * v2 布局：v1 + 三点标定 6 个 int32，数据 92 B、整条记录 108 B。
 * v3 布局：v2 + P98 零点 zero_offset，数据 96 B、整条记录 112 B。
 * v4 布局：v3 + 多点/温度补偿曲面模型（6 个 int32 + 3×3 float），数据 156 B、记录 172 B。
 * 升级到 v4 后仍能读取 v1/v2/v3 记录，避免设备升级丢参数。 */
#define PARAM_VERSION_LEGACY            (0x0001U)
#define PARAM_LEGACY_DATA_SIZE          (17U * 4U)
#define PARAM_LEGACY_RECORD_SIZE        (16U + PARAM_LEGACY_DATA_SIZE)

#define PARAM_VERSION_V2                (0x0002U)
#define PARAM_V2_DATA_SIZE              (PARAM_LEGACY_DATA_SIZE + (6U * 4U))
#define PARAM_V2_RECORD_SIZE            (16U + PARAM_V2_DATA_SIZE)

#define PARAM_VERSION_V3                (0x0003U)
#define PARAM_V3_DATA_SIZE              (PARAM_V2_DATA_SIZE + (1U * 4U))
#define PARAM_V3_RECORD_SIZE            (16U + PARAM_V3_DATA_SIZE)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  Flash 参数记录：16 B 头 + 156 B 数据，共 172 B（4 字节对齐）
* @note   CRC32 覆盖整条记录，计算时把 crc 字段本身按 0 处理。
*/
typedef struct
{
    uint32_t    magic;                                  /**< PARAM_MAGIC */
    uint16_t    version;                                /**< PARAM_VERSION */
    uint16_t    size;                                   /**< sizeof(dps_param_t) */
    uint32_t    sequence;                               /**< 保存序号，越大越新 */
    uint32_t    crc;                                    /**< 整条记录的 CRC32（crc 字段按 0 计算） */
    dps_param_t value;                                  /**< 参数数据 */
} param_record_t;

/* 记录必须为 4 字节整数倍，才能按 32 位字编程；结构体布局变化时必须同时递增版本号 */
typedef char param_record_word_check[(sizeof(param_record_t) % sizeof(uint32_t)) == 0U ? 1 : -1];

/**
* @brief  Flash 中记录的布局类型
*/
typedef enum
{
    PARAM_LAYOUT_NONE = 0,                              /**< 空白/损坏/未知版本 */
    PARAM_LAYOUT_CURRENT,                               /**< v4（P1~P18 + 标定 + 零点 + 曲面模型） */
    PARAM_LAYOUT_V3,                                    /**< v3（P1~P18 + 标定 + 零点，无曲面模型） */
    PARAM_LAYOUT_V2,                                    /**< v2（P1~P18 + 标定，无零点） */
    PARAM_LAYOUT_LEGACY                                 /**< v1（仅 P1~P18） */
} param_layout_t;

/*-------------------------------------------variables------------------------------------------*/
/**
* @brief  默认参数表（说明书明确值 + 未给出项的占位值）
* @note   P3/P4=2 秒、P18=0（常闭）来自说明书；其余项说明书未给出，
*         按文档要求不臆造常见值，统一填 0 并标注待产品确认。
*         产品给出范围/默认值后，只需修改本表。
*/
static const dps_param_t s_defaults =
{
    0,                                                  /* P1  检测1灵敏度：说明书未给出，待产品确认 */
    0,                                                  /* P2  检测2灵敏度：说明书未给出，待产品确认 */
    2,                                                  /* P3  检测1延迟：说明书明确默认 2 秒 */
    2,                                                  /* P4  检测2延迟：说明书明确默认 2 秒 */
    0,                                                  /* P5  超载上限：说明书未给出，待产品确认 */
    0,                                                  /* P6  超载下限：说明书未给出，待产品确认 */
    0,                                                  /* P7  报警恢复：说明书未给出；0=手动确认 */
    0,                                                  /* P9  显示选择：说明书未给出；0=压力 MPa */
    0,                                                  /* P10 活塞直径：说明书未给出，待产品确认 */
    0,                                                  /* P11 液压缸数量：说明书未给出，待产品确认 */
    0,                                                  /* P12 加速比：说明书未给出，待产品确认 */
    0,                                                  /* P13 平台自重：说明书未给出，待产品确认 */
    0,                                                  /* P14 系统保留 */
    0,                                                  /* P15 系统保留 */
    0,                                                  /* P16 极限压力：说明书未给出，待产品确认 */
    0,                                                  /* P17 滤波积分时间：说明书未给出，待产品确认 */
    0,                                                  /* P18 继电器极性：说明书明确默认 0（常闭） */

    /* 三点标定：原始值全 0、压力全 0 → sensor_calibration_valid() 判为无效，
     * 正常显示 "----"，必须先走 P99 标定。 */
    { 0, 0, 0 },                                        /* 标定 ADC 原始值 */
    { 0, 0, 0 },                                        /* 标定压力，0.01 MPa */

    0,                                                  /* P98 零点（DIFF）：默认 0，标定后按需清零 */

    /* 多点/温度补偿曲面模型：阶数全 0 → 模型无效，换算走三点分段线性。 */
    0,                                                  /* cal_model_m */
    0,                                                  /* cal_model_n */
    0,                                                  /* cal_p_center */
    0,                                                  /* cal_p_half */
    0,                                                  /* cal_t_center */
    0,                                                  /* cal_t_half */
    { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } }, /* cal_c */
};

static dps_param_t      s_param;                        /* RAM 工作副本 */
static param_record_t   s_record;                       /* 写记录 / 加载选中槽的暂存 */
static uint32_t         s_active_slot = PARAM_SLOT_NONE;/* 当前有效槽地址，NONE=未加载 */
static uint32_t         s_sequence = 0U;                /* 当前有效记录的序号 */
static uint16_t         s_loaded_version = 0U;          /* 本次加载的旧布局版本（0=当前版本，1=v1，2=v2） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  CRC32 单字节更新（多项式 0xEDB88320）
* @param  crc  当前 CRC（未取反）
* @param  data 输入字节
* @retval uint32_t 更新后的 CRC（未取反）
*/
static uint32_t param_crc32_update(uint32_t crc, uint8_t data)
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
* @brief  CRC32 计算（多项式 0xEDB88320，初值/结果异或 0xFFFFFFFF）
* @param  data   数据起始地址
* @param  length 字节数
* @retval uint32_t CRC32 结果
* @note   位运算实现，不依赖 std_crc 的时钟与寄存器配置，代码量小。
*/
static uint32_t param_crc32(const uint8_t *data, uint32_t length)
{
    uint32_t crc = 0xFFFFFFFFUL;

    while (length-- > 0U)
    {
        crc = param_crc32_update(crc, *data++);
    }

    return crc ^ 0xFFFFFFFFUL;
}

/**
* @brief  按旧版布局长度计算整条记录的 CRC32（不复制到 RAM）
* @param  record      Flash 中的旧版记录起始地址
* @param  record_size 旧版整条记录长度（v1=84 B，v2=108 B）
* @retval uint32_t CRC32 结果
* @note   CRC 覆盖整条记录，计算时把 12~15 字节的 crc 字段当 0；
*         直接按 Flash 内存映射分段计算，避免为迁移再多一个记录缓冲。
*/
static uint32_t param_crc32_old(const uint8_t *record, uint32_t record_size)
{
    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t i;

    for (i = 0U; i < 12U; i++)
    {
        crc = param_crc32_update(crc, record[i]);
    }
    for (i = 0U; i < 4U; i++)
    {
        crc = param_crc32_update(crc, 0U);
    }
    for (i = 16U; i < record_size; i++)
    {
        crc = param_crc32_update(crc, record[i]);
    }

    return crc ^ 0xFFFFFFFFUL;
}

/**
* @brief  识别记录头对应的布局版本
* @param  record Flash 中的记录指针
* @retval PARAM_LAYOUT_NONE/CURRENT/LEGACY
* @note   只读 16 B 头部，用于比较两个槽的新旧；CRC 在真正读取时再校验。
*/
static param_layout_t param_layout_of(const param_record_t *record)
{
    if (record->magic != PARAM_MAGIC)
    {
        return PARAM_LAYOUT_NONE;
    }

    if ((record->version == PARAM_VERSION) && (record->size == (uint16_t)sizeof(dps_param_t)))
    {
        return PARAM_LAYOUT_CURRENT;
    }

    if ((record->version == PARAM_VERSION_V3) &&
        (record->size == (uint16_t)PARAM_V3_DATA_SIZE))
    {
        return PARAM_LAYOUT_V3;
    }

    if ((record->version == PARAM_VERSION_V2) &&
        (record->size == (uint16_t)PARAM_V2_DATA_SIZE))
    {
        return PARAM_LAYOUT_V2;
    }

    if ((record->version == PARAM_VERSION_LEGACY) &&
        (record->size == (uint16_t)PARAM_LEGACY_DATA_SIZE))
    {
        return PARAM_LAYOUT_LEGACY;
    }

    return PARAM_LAYOUT_NONE;
}

/**
* @brief  读取并校验一条 v1 记录，映射到当前结构（标定字段清零）
* @param  address 槽起始地址
* @param  out     输出：映射后的当前格式记录
* @retval true=记录合法，false=空白/损坏
* @note   字段顺序/类型与 v1 完全一致，直接按字节搬运；标定字段保持 0，
*         因此迁移后的设备处于“未标定”状态，需要重新执行 P99。
*/
static bool param_slot_read_legacy(uint32_t address, param_record_t *out)
{
    const uint8_t *record = (const uint8_t *)address;
    const param_record_t *header = (const param_record_t *)address;

    if (param_crc32_old(record, PARAM_LEGACY_RECORD_SIZE) != header->crc)
    {
        return false;
    }

    memset(out, 0, sizeof(param_record_t));
    out->magic = PARAM_MAGIC;
    out->version = PARAM_VERSION;
    out->size = (uint16_t)sizeof(dps_param_t);
    out->sequence = header->sequence;
    out->crc = header->crc;
    memcpy(&out->value, record + 16U, PARAM_LEGACY_DATA_SIZE);

    return true;
}

/**
* @brief  读取并校验一条 v2 记录，映射到当前结构（新增的零点字段清零）
* @param  address 槽起始地址
* @param  out     输出：映射后的当前格式记录
* @retval true=记录合法，false=空白/损坏
* @note   v1~v4 的 P1~P18 与三点标定字段顺序完全一致，直接按字节搬运；
*         仅追加在末尾的 zero_offset 与曲面模型字段置 0，因此升级后标定数据不丢失。
*/
static bool param_slot_read_v2(uint32_t address, param_record_t *out)
{
    const uint8_t *record = (const uint8_t *)address;
    const param_record_t *header = (const param_record_t *)address;

    if (param_crc32_old(record, PARAM_V2_RECORD_SIZE) != header->crc)
    {
        return false;
    }

    memset(out, 0, sizeof(param_record_t));
    out->magic = PARAM_MAGIC;
    out->version = PARAM_VERSION;
    out->size = (uint16_t)sizeof(dps_param_t);
    out->sequence = header->sequence;
    out->crc = header->crc;
    memcpy(&out->value, record + 16U, PARAM_V2_DATA_SIZE);

    return true;
}

/**
* @brief  读取并校验一条 v3 记录，映射到当前结构（新增的曲面模型字段清零）
* @param  address 槽起始地址
* @param  out     输出：映射后的当前格式记录
* @retval true=记录合法，false=空白/损坏
* @note   v1~v4 的 P1~P18、三点标定与 zero_offset 顺序完全一致，直接按字节搬运；
*         v4 追加的曲面模型字段保持 0，因此升级后三点标定与零点不丢失。
*/
static bool param_slot_read_v3(uint32_t address, param_record_t *out)
{
    const uint8_t *record = (const uint8_t *)address;
    const param_record_t *header = (const param_record_t *)address;

    if (param_crc32_old(record, PARAM_V3_RECORD_SIZE) != header->crc)
    {
        return false;
    }

    memset(out, 0, sizeof(param_record_t));
    out->magic = PARAM_MAGIC;
    out->version = PARAM_VERSION;
    out->size = (uint16_t)sizeof(dps_param_t);
    out->sequence = header->sequence;
    out->crc = header->crc;
    memcpy(&out->value, record + 16U, PARAM_V3_DATA_SIZE);

    return true;
}

/**
* @brief  读取并校验一个参数槽（支持当前版本、v3/v2/v1 迁移）
* @param  address 槽起始地址（512 B 页首）
* @param  out     校验成功时的记录副本
* @retval true=记录合法，false=空白/损坏/未知版本
* @note   Flash 是内存映射的，直接按结构体读取；校验时把 crc 字段清零后重算。
*/
static bool param_slot_read(uint32_t address, param_record_t *out)
{
    const param_record_t *record = (const param_record_t *)address;
    param_layout_t layout = param_layout_of(record);
    uint32_t crc;

    if (layout == PARAM_LAYOUT_LEGACY)
    {
        return param_slot_read_legacy(address, out);
    }

    if (layout == PARAM_LAYOUT_V3)
    {
        return param_slot_read_v3(address, out);
    }

    if (layout == PARAM_LAYOUT_V2)
    {
        return param_slot_read_v2(address, out);
    }

    if (layout != PARAM_LAYOUT_CURRENT)
    {
        return false;
    }

    memcpy(out, record, sizeof(param_record_t));

    crc = out->crc;
    out->crc = 0U;
    if (param_crc32((const uint8_t *)out, (uint32_t)sizeof(param_record_t)) != crc)
    {
        return false;
    }

    out->crc = crc;
    return true;
}

/**
* @brief  擦除并写入一个参数槽
* @param  address 槽起始地址
* @param  rec     待写记录（CRC 已计算）
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @note   写前解锁目标页所在 WRP 位（FLASH_SINGLE_WRP_SIZE=8 KB 一位），
*         写后恢复原 WRP 值并重新上锁，避免改变其它区域的保护状态。
*         WRP 位为 1 表示不保护，与官方 bsp_flash_unlock_wrp 示例一致。
*/
static param_status_t param_slot_write(uint32_t address, const param_record_t *rec)
{
    const uint32_t *words = (const uint32_t *)rec;
    uint32_t word_count = (uint32_t)(sizeof(param_record_t) / sizeof(uint32_t));
    uint32_t wrp_backup;
    uint32_t wrp_index;
    uint32_t i;
    param_status_t status = PARAM_OK;

    std_flash_clear_flag(FLASH_FLAG_EOP | FLASH_FLAG_WRPERR);

    std_flash_unlock();
    if (std_flash_get_lock_status())
    {
        return PARAM_ERR_FLASH;
    }

    /* 解锁目标页所在的写保护位，退出时恢复原值 */
    wrp_backup = std_flash_get_wrp();
    wrp_index = (address & (~FLASH_MEM_BASE)) / FLASH_SINGLE_WRP_SIZE;
    std_flash_set_wrp(wrp_backup | (1UL << wrp_index));

    if (std_flash_page_erase(address) != STD_OK)
    {
        status = PARAM_ERR_FLASH;
    }

    for (i = 0U; (i < word_count) && (status == PARAM_OK); i++)
    {
        if (std_flash_word_program(address + (i * 4U), words[i]) != STD_OK)
        {
            status = PARAM_ERR_FLASH;
        }
    }

    /* 回读校验：确认 Flash 内容与 RAM 记录逐字节一致 */
    if ((status == PARAM_OK) &&
        (memcmp((const void *)address, (const void *)rec, sizeof(param_record_t)) != 0))
    {
        status = PARAM_ERR_VERIFY;
    }

    std_flash_set_wrp(wrp_backup);
    std_flash_lock();

    return status;
}

/**
* @brief  从两个槽中选择序号较新的合法记录
* @retval PARAM_OK / PARAM_ERR_NO_DATA
* @note   先只读两个槽的记录头比较序号，再完整读取选中的槽；
*         新槽 CRC 失败时回退到另一个槽。只使用一个记录缓冲，节省静态 RAM。
*/
param_status_t param_load(void)
{
    const param_record_t *record_a = (const param_record_t *)PARAM_SLOT_A_ADDR;
    const param_record_t *record_b = (const param_record_t *)PARAM_SLOT_B_ADDR;
    bool valid_a = (param_layout_of(record_a) != PARAM_LAYOUT_NONE);
    bool valid_b = (param_layout_of(record_b) != PARAM_LAYOUT_NONE);
    uint32_t first_addr;
    uint32_t second_addr;
    bool second_valid;
    uint32_t chosen_addr;

    s_loaded_version = 0U;

    if (!valid_a && !valid_b)
    {
        return PARAM_ERR_NO_DATA;
    }

    if (valid_a && valid_b)
    {
        /* 序号比较使用有符号差值，允许 uint32_t 回绕 */
        if ((int32_t)(record_b->sequence - record_a->sequence) > 0)
        {
            first_addr = PARAM_SLOT_B_ADDR;
            second_addr = PARAM_SLOT_A_ADDR;
        }
        else
        {
            first_addr = PARAM_SLOT_A_ADDR;
            second_addr = PARAM_SLOT_B_ADDR;
        }
        second_valid = true;
    }
    else if (valid_a)
    {
        first_addr = PARAM_SLOT_A_ADDR;
        second_addr = PARAM_SLOT_B_ADDR;
        second_valid = false;
    }
    else
    {
        first_addr = PARAM_SLOT_B_ADDR;
        second_addr = PARAM_SLOT_A_ADDR;
        second_valid = false;
    }

    /* 先读序号较新的槽；CRC 校验失败时再回退到另一个槽 */
    chosen_addr = first_addr;
    if (!param_slot_read(first_addr, &s_record))
    {
        if (!second_valid || !param_slot_read(second_addr, &s_record))
        {
            return PARAM_ERR_NO_DATA;
        }
        chosen_addr = second_addr;
    }

    s_param = s_record.value;
    s_active_slot = chosen_addr;
    s_sequence = s_record.sequence;

    switch (param_layout_of((const param_record_t *)chosen_addr))
    {
        case PARAM_LAYOUT_LEGACY:
            s_loaded_version = 1U;
            break;

        case PARAM_LAYOUT_V2:
            s_loaded_version = 2U;
            break;

        case PARAM_LAYOUT_V3:
            s_loaded_version = 3U;
            break;

        default:
            s_loaded_version = 0U;
            break;
    }

    return PARAM_OK;
}

/**
* @brief  参数模块初始化
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @note   无合法记录时加载默认值并立即写入 Flash；写失败仍保留 RAM 默认值，
*         调用方可继续运行，下次上电会再次尝试。
*         若加载到 v1/v2/v3 记录（升级前的布局），先按旧长度校验，再自动改写成当前版本；
*         迁移写失败不影响本次运行的 RAM 参数，下次上电会重试。
*/
param_status_t param_init(void)
{
    param_status_t status;

    status = param_load();
    if (status == PARAM_OK)
    {
        if (s_loaded_version == 0U)
        {
            rt_kprintf("param: loaded slot %c, seq=%u\r\n",
                       (s_active_slot == PARAM_SLOT_A_ADDR) ? 'A' : 'B',
                       (unsigned int)s_sequence);
        }
        else
        {
            rt_kprintf("param: loaded slot %c, seq=%u (v%u)\r\n",
                       (s_active_slot == PARAM_SLOT_A_ADDR) ? 'A' : 'B',
                       (unsigned int)s_sequence,
                       (unsigned int)s_loaded_version);
        }

        if (s_loaded_version != 0U)
        {
            status = param_save();
            if (status == PARAM_OK)
            {
                rt_kprintf("param: migrated to v%u, seq=%u\r\n",
                           (unsigned int)PARAM_VERSION, (unsigned int)s_sequence);
            }
            else
            {
                rt_kprintf("!!! param: migration write failed (%d), retry next boot\r\n",
                           (int)status);
            }

            s_loaded_version = 0U;
        }

        return PARAM_OK;
    }

    rt_kprintf("param: no valid record, loading defaults\r\n");

    s_param = s_defaults;
    s_active_slot = PARAM_SLOT_NONE;
    s_sequence = 0U;

    status = param_save();
    if (status == PARAM_OK)
    {
        rt_kprintf("param: defaults written, seq=%u\r\n", (unsigned int)s_sequence);
    }
    else
    {
        rt_kprintf("!!! param: defaults write failed (%d)\r\n", (int)status);
    }

    return status;
}

/**
* @brief  保存当前 RAM 参数（对应 P8=1 保存全部参数）
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @note   每次写入非活动槽；只有写入并回读成功才切换到新槽。
*/
param_status_t param_save(void)
{
    uint32_t target;
    uint32_t next_sequence;
    param_status_t status;

    /* A/B 轮换：活动槽为 A 时写 B，否则写 A；首次保存写 A */
    target = (s_active_slot == PARAM_SLOT_A_ADDR) ? PARAM_SLOT_B_ADDR : PARAM_SLOT_A_ADDR;
    next_sequence = (s_active_slot == PARAM_SLOT_NONE) ? 1U : (s_sequence + 1U);

    s_record.magic = PARAM_MAGIC;
    s_record.version = PARAM_VERSION;
    s_record.size = (uint16_t)sizeof(dps_param_t);
    s_record.sequence = next_sequence;
    s_record.crc = 0U;
    s_record.value = s_param;
    s_record.crc = param_crc32((const uint8_t *)&s_record, (uint32_t)sizeof(param_record_t));

    status = param_slot_write(target, &s_record);
    if (status == PARAM_OK)
    {
        s_active_slot = target;
        s_sequence = next_sequence;
    }

    return status;
}

/**
* @brief  恢复出厂默认参数并立即保存
* @retval 同 param_save()
*/
param_status_t param_factory_reset(void)
{
    s_param = s_defaults;
    return param_save();
}

/**
* @brief  获取 RAM 工作副本
* @retval 参数结构体指针（始终非空）
*/
dps_param_t *param_get(void)
{
    return &s_param;
}

/**
* @brief  获取默认参数表
* @retval 指向只读默认参数表的指针
*/
const dps_param_t *param_defaults(void)
{
    return &s_defaults;
}

/**
* @brief  当前 RAM 参数是否等于默认值
* @retval true=与默认表完全一致
*/
bool param_is_default(void)
{
    return (memcmp(&s_param, &s_defaults, sizeof(dps_param_t)) == 0);
}
