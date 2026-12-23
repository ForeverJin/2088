

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include <string.h>
#include "param.h"
#include "sensor.h"                                     /* SENSOR_PRESSURE_MAX（默认量程） */
#include "app_measure.h"                                /* dot 自动限制 / 显示换算 */

/*-------------------------------------------defines--------------------------------------------*/
#define PARAM_MAGIC                     (0x44505331UL)   /* "DPS1"：D-P-S + 布局版本1 */
#define PARAM_VERSION                   (0x000BU)        /* 参数布局版本，字段/单位变化必须递增 */
#define PARAM_SLOT_NONE                 (0x00000000UL)  /* 尚未从 Flash 加载到记录 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  Flash 参数记录：16 B 头 + 参数数据，共 192 B（4 字节对齐）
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

/*-------------------------------------------variables------------------------------------------*/
/**
* @brief  默认参数表（说明书明确值 + 未给出项的占位值）
* @note   说明书未给出其余项，按文档要求不臆造常见值，统一填 0 并标注待产品确认。
*         产品给出范围/默认值后，只需修改本表。
*/
static const dps_param_t s_defaults =
{
    /* 普通用户菜单 */
    1,                                                  /* Adr 从站地址：1 */
    PARAM_BAUD_DEFAULT_CODE,                            /* bot 波特率：9600 */
    PARAM_PARITY_NONE,                                  /* Pty 无校验 */
    PARAM_UNIT_MPA,                                     /* Unt 用户单位：MPa */
    PARAM_DECIMAL_DEFAULT,                              /* dot 用户小数位：2 */
    PARAM_SHO_PV,                                       /* SHO 显示 PV */

    /* 高级用户菜单 */
    0,                                                  /* dAL 超量程报警关闭 */
    0,                                                  /* oFS 显示偏移 0 kPa */
    PARAM_COEFF_X10000_ONE,                             /* COE 1.0000 */
    PARAM_FILTER_MID,                                   /* FIL 中 */
    PARAM_ENDIAN_BIG,                                   /* LAg 大端 */

    /* 生产调试菜单 */
    0,                                                  /* dAt 生产编号 0 */
    PARAM_UNIT_MPA,                                     /* 工厂单位 MPa */
    PARAM_DECIMAL_DEFAULT,                              /* 工厂小数位 2 */
    0,                                                  /* dPL 标定下限 0 kPa */
    SENSOR_PRESSURE_MAX,                                /* dPH 标定上限 99990 kPa */
    80,                                                 /* PGA 默认对应当前 AFE 总增益 13.3×5×1.2≈80 */
    3,                                                  /* LIn 默认 3 点 */
    { 0, SENSOR_PRESSURE_MAX / 2, SENSOR_PRESSURE_MAX, 0, 0 }, /* 标定点压力按量程均分 */
    0,                                                  /* bSL 变送器量程下限 */
    SENSOR_PRESSURE_MAX,                                /* bSH 变送器量程上限 */
    0,                                                  /* ZrO 零满屏蔽关闭 */

    /* 零点 / PV 清零 */
    0,                                                  /* zero_offset */
    0,                                                  /* zero_offset_backup */
    0,                                                  /* zero_backup_valid */

    /* 多点/温度补偿曲面模型：阶数全 0 → 模型无效，设备呈“未标定”状态。 */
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
static struct rt_mutex  s_param_lock;                   /* 落盘互斥量：菜单线程与 485 线程都会写参数 */
static bool             s_param_lock_ready;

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
* @brief  判断记录头是否属于当前布局
* @param  record Flash 中的记录指针
* @retval true=magic/version/size 与当前布局一致
* @note   只读 16 B 头部，用于比较两个槽的新旧；CRC 在真正读取时再校验。
*/
static bool param_header_valid(const param_record_t *record)
{
    return (record->magic == PARAM_MAGIC) &&
           (record->version == PARAM_VERSION) &&
           (record->size == (uint16_t)sizeof(dps_param_t));
}

/**
* @brief  读取并校验一个参数槽（只支持当前布局）
* @param  address 槽起始地址（512 B 页首）
* @param  out     校验成功时的记录副本
* @retval true=记录合法，false=空白/损坏/布局不匹配
* @note   Flash 是内存映射的，直接按结构体读取；校验时把 crc 字段清零后重算。
*/
static bool param_slot_read(uint32_t address, param_record_t *out)
{
    const param_record_t *record = (const param_record_t *)address;
    uint32_t crc;

    if (!param_header_valid(record))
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
* @brief  按 dPL/dPH/LIn 重新均分校正点压力
* @param  p 参数结构体
* @retval 无
* @note   menu 与 485 写 LIn/dPL/dPH 共用；dPL>dPH 时自然生成递减序列（供单调递减标定）。
*/
void param_recalc_cal_points(dps_param_t *p)
{
    int32_t n;
    int32_t i;
    int64_t span;

    if (p == NULL)
    {
        return;
    }

    n = p->cal_point_count;
    if ((n != 3) && (n != 5))
    {
        n = 2;
        p->cal_point_count = n;
    }

    span = (int64_t)p->range_high - (int64_t)p->range_low;
    for (i = 0; i < n; i++)
    {
        p->cal_point_pressure[i] = (int32_t)((int64_t)p->range_low + (span * i) / (n - 1));
    }
}

/**
* @brief  判断校正点压力是否与 dPL/dPH/LIn 一致（允许中间点手工修改）
* @param  p 参数结构体
* @retval true=一致
*/
static bool param_cal_points_consistent(const dps_param_t *p)
{
    int32_t n = p->cal_point_count;
    int32_t dir;
    int32_t i;

    if ((n != 2) && (n != 3) && (n != 5))
    {
        return false;
    }
    if (p->range_low == p->range_high)
    {
        return false;
    }
    if ((p->cal_point_pressure[0] != p->range_low) ||
        (p->cal_point_pressure[n - 1] != p->range_high))
    {
        return false;
    }

    dir = (p->range_high > p->range_low) ? 1 : -1;
    for (i = 1; i < n; i++)
    {
        int32_t delta = p->cal_point_pressure[i] - p->cal_point_pressure[i - 1];

        if ((dir > 0) ? (delta <= 0) : (delta >= 0))
        {
            return false;
        }
    }

    return true;
}

/**
* @brief  归一化参数：dot 自动限制、校正点按量程重建
* @param  p 参数结构体
* @retval true=有字段被修改
*/
bool param_normalize(dps_param_t *p)
{
    bool changed = false;
    int32_t n;
    uint8_t limit;

    if (p == NULL)
    {
        return false;
    }

    n = p->cal_point_count;
    if ((n != 2) && (n != 3) && (n != 5))
    {
        p->cal_point_count = 2;
        changed = true;
    }
    if ((p->range_low != p->range_high) && !param_cal_points_consistent(p))
    {
        param_recalc_cal_points(p);
        changed = true;
    }

    if (p->user_dot < PARAM_DECIMAL_MIN)
    {
        p->user_dot = PARAM_DECIMAL_MIN;
        changed = true;
    }
    limit = app_measure_dot_limit(p->user_unit, p->range_low, p->range_high);
    if (p->user_dot > (int32_t)limit)
    {
        p->user_dot = limit;
        changed = true;
    }

    if (p->factory_dot < PARAM_DECIMAL_MIN)
    {
        p->factory_dot = PARAM_DECIMAL_MIN;
        changed = true;
    }
    limit = app_measure_dot_limit(p->factory_unit, p->range_low, p->range_high);
    if (p->factory_dot > (int32_t)limit)
    {
        p->factory_dot = limit;
        changed = true;
    }

    return changed;
}

/**
* @brief  校验一组参数是否满足全部静态约束
* @param  p 参数结构体
* @retval true=合法
*/
bool param_validate(const dps_param_t *p)
{
    int32_t max_pressure = SENSOR_PRESSURE_MAX;

    if (p == NULL)
    {
        return false;
    }

    if ((p->slave_addr < 1) || (p->slave_addr > 247) ||
        (p->baud_code < 0) || (p->baud_code >= (int32_t)PARAM_BAUD_COUNT) ||
        (p->parity < 0) || (p->parity > 2))
    {
        return false;
    }
    if ((p->user_unit < 0) || (p->user_unit >= (int32_t)PARAM_UNIT_COUNT) ||
        (p->factory_unit < 0) || (p->factory_unit >= (int32_t)PARAM_UNIT_COUNT))
    {
        return false;
    }
    if ((p->user_dot < PARAM_DECIMAL_MIN) || (p->user_dot > PARAM_DECIMAL_MAX) ||
        (p->factory_dot < PARAM_DECIMAL_MIN) || (p->factory_dot > PARAM_DECIMAL_MAX))
    {
        return false;
    }
    if (p->user_dot > (int32_t)app_measure_dot_limit(p->user_unit, p->range_low, p->range_high) ||
        p->factory_dot > (int32_t)app_measure_dot_limit(p->factory_unit, p->range_low, p->range_high))
    {
        return false;
    }
    if ((p->display_sho < 0) || (p->display_sho > 2) ||
        (p->alarm_enable < 0) || (p->alarm_enable > 1) ||
        (p->filter_level < 0) || (p->filter_level > 2) ||
        (p->endianness < 0) || (p->endianness > 1))
    {
        return false;
    }
    if ((p->coeff_x10000 < PARAM_COEFF_X10000_MIN) ||
        (p->coeff_x10000 > PARAM_COEFF_X10000_MAX) ||
        (p->prod_id < 0) || (p->prod_id > 99999))
    {
        return false;
    }
    if ((p->offset < -max_pressure) || (p->offset > max_pressure) ||
        (p->zero_offset < -max_pressure) || (p->zero_offset > max_pressure) ||
        (p->zero_offset_backup < -max_pressure) || (p->zero_offset_backup > max_pressure))
    {
        return false;
    }
    if ((p->range_low < -max_pressure) || (p->range_low > max_pressure) ||
        (p->range_high < -max_pressure) || (p->range_high > max_pressure) ||
        (p->range_low == p->range_high))
    {
        return false;
    }
    if ((p->range_out_low < -max_pressure) || (p->range_out_low > max_pressure) ||
        (p->range_out_high < -max_pressure) || (p->range_out_high > max_pressure) ||
        (p->range_out_low == p->range_out_high))
    {
        return false;
    }
    if ((p->pga < 1) || (p->pga > 128) ||
        (p->zero_suppress < 0) || (p->zero_suppress > PARAM_ZERO_SUPPRESS_MAX))
    {
        return false;
    }
    if (!param_cal_points_consistent(p))
    {
        return false;
    }

    return true;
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
    bool valid_a = param_header_valid(record_a);
    bool valid_b = param_header_valid(record_b);
    uint32_t first_addr;
    uint32_t second_addr;
    bool second_valid;
    uint32_t chosen_addr;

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

    return PARAM_OK;
}

/**
* @brief  参数模块初始化
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @note   无合法记录时加载默认值并立即写入 Flash；写失败仍保留 RAM 默认值，
*         调用方可继续运行，下次上电会再次尝试。
*         加载成功后执行 param_normalize()（dot 自动限制、校正点一致性重建），
*         若有修正则立即提交保存。只支持当前布局（PARAM_VERSION），无旧版本迁移。
*/
param_status_t param_init(void)
{
    param_status_t status;

    /* 菜单线程与 485 线程都会落盘：先建互斥量（之后的 param_save 都会取它）。
     * 放在加载之前，无记录时的默认值写入同样受保护。 */
    if (rt_mutex_init(&s_param_lock, "param", RT_IPC_FLAG_FIFO) == RT_EOK)
    {
        s_param_lock_ready = true;
    }
    else
    {
        rt_kprintf("!!! param: mutex init failed, saves are not serialized\r\n");
    }

    status = param_load();
    if (status == PARAM_OK)
    {
        rt_kprintf("param: loaded slot %c, seq=%u\r\n",
                   (s_active_slot == PARAM_SLOT_A_ADDR) ? 'A' : 'B',
                   (unsigned int)s_sequence);

        if (param_normalize(&s_param))
        {
            rt_kprintf("param: normalized loaded parameters\r\n");
            (void)param_commit(&s_param);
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
* @brief  取参数落盘互斥量
* @retval 无
* @note   只在线程上下文调用；互斥量未建立时直接放行（param_init 之前的极端情况）。
*/
static void param_lock(void)
{
    if (s_param_lock_ready)
    {
        (void)rt_mutex_take(&s_param_lock, RT_WAITING_FOREVER);
    }
}

/**
* @brief  释放参数落盘互斥量
* @retval 无
*/
static void param_unlock(void)
{
    if (s_param_lock_ready)
    {
        (void)rt_mutex_release(&s_param_lock);
    }
}

/**
* @brief  写入候选参数并落盘（调用方已持有互斥量）
* @param  value 候选参数（可为暂存区 &s_record.value）
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @note   只有写入并回读成功才切换到新槽并更新 RAM 工作副本；失败时 RAM 不变。
*/
static param_status_t param_write_locked(const dps_param_t *value)
{
    uint32_t target;
    uint32_t next_sequence;
    param_status_t status;
    rt_base_t level;

    if (value == NULL)
    {
        return PARAM_ERR_FLASH;
    }

    /* A/B 轮换：活动槽为 A 时写 B，否则写 A；首次保存写 A */
    target = (s_active_slot == PARAM_SLOT_A_ADDR) ? PARAM_SLOT_B_ADDR : PARAM_SLOT_A_ADDR;
    next_sequence = (s_active_slot == PARAM_SLOT_NONE) ? 1U : (s_sequence + 1U);

    if (value != &s_record.value)
    {
        s_record.value = *value;
    }
    s_record.magic = PARAM_MAGIC;
    s_record.version = PARAM_VERSION;
    s_record.size = (uint16_t)sizeof(dps_param_t);
    s_record.sequence = next_sequence;
    s_record.crc = 0U;
    s_record.crc = param_crc32((const uint8_t *)&s_record, (uint32_t)sizeof(param_record_t));

    status = param_slot_write(target, &s_record);
    if (status == PARAM_OK)
    {
        s_active_slot = target;
        s_sequence = next_sequence;

        /* Flash 已成功，再切换 RAM 副本；测量线程可能正在读，关中断拷贝 */
        level = rt_hw_interrupt_disable();
        s_param = s_record.value;
        rt_hw_interrupt_enable(level);
    }

    return status;
}

/**
* @brief  事务式提交候选参数
* @param  candidate 候选参数
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
*/
param_status_t param_commit(const dps_param_t *candidate)
{
    param_status_t status;

    param_lock();
    status = param_write_locked(candidate);
    param_unlock();

    return status;
}

/**
* @brief  带序号校验的事务式提交
* @param  candidate         候选参数
* @param  expected_sequence 期望的当前序号
* @retval PARAM_OK / PARAM_ERR_CONFLICT / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
*/
param_status_t param_commit_checked(const dps_param_t *candidate, uint32_t expected_sequence)
{
    param_status_t status;

    param_lock();
    if (s_sequence != expected_sequence)
    {
        status = PARAM_ERR_CONFLICT;
    }
    else
    {
        status = param_write_locked(candidate);
    }
    param_unlock();

    return status;
}

/**
* @brief  开始“读-改-写”事务（复用 s_record.value 作暂存区）
* @retval 暂存区指针
*/
dps_param_t *param_stage_lock(void)
{
    param_lock();
    s_record.value = s_param;
    return &s_record.value;
}

/**
* @brief  提交暂存区并释放互斥量
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
*/
param_status_t param_stage_commit(void)
{
    param_status_t status;

    status = param_write_locked(&s_record.value);
    param_unlock();

    return status;
}

/**
* @brief  放弃暂存区并释放互斥量
* @retval 无
*/
void param_stage_cancel(void)
{
    param_unlock();
}

/**
* @brief  当前参数保存序号
* @retval uint32_t 序号
*/
uint32_t param_sequence(void)
{
    return s_sequence;
}

/**
* @brief  保存当前 RAM 参数（兼容旧调用；新代码优先用 param_commit）
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
*/
param_status_t param_save(void)
{
    return param_commit(&s_param);
}

/**
* @brief  恢复出厂默认参数并立即保存
* @retval 同 param_save()
* @note   事务式：只有默认值写入成功才替换 RAM；失败时 RAM 保持原参数。
*/
param_status_t param_factory_reset(void)
{
    return param_commit(&s_defaults);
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
