/************************************************************************************************/
/**
* @file               bl_proto.c
* @author             2088 Project
* @brief              Bootloader 升级协议实现（帧格式与命令见 bl_proto.h 文件头）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "bl_proto.h"
#include "bl_uart.h"
#include "bl_flash.h"
#include "bl_sys.h"
#include "bl_layout.h"
#include "bl_crypto.h"
#include "std.h"

/*-------------------------------------------defines--------------------------------------------*/
#define BL_RX_BYTE_TIMEOUT_MS           (100U)      /* 同步/帧内每字节等待上限 */
#define BL_RESET_DELAY_MS               (20U)       /* 应答发出后等总线空闲再复位 */

#define BL_HEADER_SIZE                  (4U)        /* CMD + SEQ + LEN_L + LEN_H */
#define BL_REPLY_MAX                    (BL_FRAME_OVERHEAD + 8U)

/*-------------------------------------------variables------------------------------------------*/
static uint8_t s_frame[BL_HEADER_SIZE + BL_FRAME_MAX_PAYLOAD];   /* 帧头 + 负载 */
static uint8_t s_reply[BL_REPLY_MAX];
static uint32_t s_total_len = 0U;                                /* BEGIN 给的镜像字节数 */
static uint32_t s_next_offset = 0U;                              /* 下一块的偏移（协议 v2 顺序块） */
static uint32_t s_blocks = 0U;                                   /* 已写块数（SEQ=块数低 8 位，mod 256） */
static uint16_t s_last_len = 0U;                                 /* 刚写成功块的字节数（重发用） */
static bool s_begun = false;                                     /* 已收到 BEGIN */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  Modbus CRC16（多项式 0xA001 反射，初值 0xFFFF）
* @param  data 数据
* @param  len  字节数
* @retval uint16_t CRC16
*/
static uint16_t bl_crc16(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFFU;
    uint16_t i;
    uint8_t bit;

    for (i = 0U; i < len; i++)
    {
        crc ^= (uint16_t)data[i];
        for (bit = 0U; bit < 8U; bit++)
        {
            if ((crc & 1U) != 0U)
            {
                crc = (uint16_t)((crc >> 1) ^ 0xA001U);
            }
            else
            {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }

    return crc;
}

/**
* @brief  读小端 u32
* @param  p 字节指针
* @retval uint32_t 数值
*/
static uint32_t bl_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/**
* @brief  发送应答帧：SOF + CMD|0x80 + SEQ + LEN + STATUS + 附加数据 + CRC16
* @param  cmd       请求命令
* @param  seq       请求 SEQ
* @param  status    BL_ST_*
* @param  extra     附加数据（可为 NULL）
* @param  extra_len 附加数据字节数
* @retval 无
*/
static void bl_send_reply(uint8_t cmd, uint8_t seq, uint8_t status,
                          const uint8_t *extra, uint8_t extra_len)
{
    uint16_t idx = 0U;
    uint16_t payload_len = (uint16_t)extra_len + 1U;
    uint16_t crc;
    uint8_t i;

    s_reply[idx++] = BL_FRAME_SOF0;
    s_reply[idx++] = BL_FRAME_SOF1;
    s_reply[idx++] = (uint8_t)(cmd | BL_RSP_FLAG);
    s_reply[idx++] = seq;
    s_reply[idx++] = (uint8_t)(payload_len & 0xFFU);
    s_reply[idx++] = (uint8_t)(payload_len >> 8);
    s_reply[idx++] = status;
    for (i = 0U; i < extra_len; i++)
    {
        s_reply[idx++] = extra[i];
    }

    crc = bl_crc16(&s_reply[2], (uint16_t)(idx - 2U));
    s_reply[idx++] = (uint8_t)(crc & 0xFFU);
    s_reply[idx++] = (uint8_t)(crc >> 8);

    bl_uart_send(s_reply, idx);
}

/**
* @brief  收一帧：同步 AA 55 → 帧头 → 负载 → CRC16 校验
* @param  cmd 输出：命令
* @param  seq 输出：SEQ
* @param  len 输出：负载长度
* @retval true=收到一帧且 CRC 正确；false=超时或帧不合法（丢弃）
* @note   负载放在 s_frame[BL_HEADER_SIZE] 起。
*/
static bool bl_recv_frame(uint8_t *cmd, uint8_t *seq, uint16_t *len)
{
    uint8_t b;
    uint8_t prev = 0U;
    uint8_t i;
    uint16_t payload_len;
    uint16_t crc_rx;
    uint16_t crc_calc;

    /* 等待 AA 55 同步头（空闲时每 100 ms 返回一次继续等） */
    for (;;)
    {
        if (!bl_uart_rx_byte(&b, BL_RX_BYTE_TIMEOUT_MS))
        {
            return false;
        }
        if ((prev == BL_FRAME_SOF0) && (b == BL_FRAME_SOF1))
        {
            break;
        }
        prev = b;
    }

    for (i = 0U; i < BL_HEADER_SIZE; i++)
    {
        if (!bl_uart_rx_byte(&s_frame[i], BL_RX_BYTE_TIMEOUT_MS))
        {
            return false;
        }
    }

    payload_len = (uint16_t)s_frame[2] | ((uint16_t)s_frame[3] << 8);
    if (payload_len > BL_FRAME_MAX_PAYLOAD)
    {
        return false;
    }

    for (i = 0U; i < payload_len; i++)
    {
        if (!bl_uart_rx_byte(&s_frame[BL_HEADER_SIZE + i], BL_RX_BYTE_TIMEOUT_MS))
        {
            return false;
        }
    }

    if (!bl_uart_rx_byte(&b, BL_RX_BYTE_TIMEOUT_MS))
    {
        return false;
    }
    crc_rx = (uint16_t)b;
    if (!bl_uart_rx_byte(&b, BL_RX_BYTE_TIMEOUT_MS))
    {
        return false;
    }
    crc_rx |= (uint16_t)((uint16_t)b << 8);

    crc_calc = bl_crc16(s_frame, (uint16_t)(BL_HEADER_SIZE + payload_len));
    if (crc_calc != crc_rx)
    {
        return false;                                           /* 坏帧丢弃，等主机重发 */
    }

    *cmd = s_frame[0];
    *seq = s_frame[1];
    *len = payload_len;

    return true;
}

/**
* @brief  进程升级命令并应答
* @param  cmd     命令
* @param  seq     SEQ（DATA 为页号）
* @param  payload 负载
* @param  len     负载长度
* @retval 无（END 提交成功或 REBOOT 后复位，不返回）
*/
static void bl_handle(uint8_t cmd, uint8_t seq, uint8_t *payload, uint16_t len)
{
    uint8_t extra[3];
    uint32_t total_len;
    uint32_t block_offset;
    uint32_t expected;
    uint32_t crc_rx;
    uint32_t crc_act;
    bl_flash_err_t ferr;

    switch (cmd)
    {
    case BL_CMD_PING:
        if (len != 0U)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
            break;
        }
        extra[0] = BL_PROTO_VERSION;
        extra[1] = (uint8_t)((APP_SIZE / BL_FLASH_PAGE_SIZE) & 0xFFU);
        extra[2] = (uint8_t)((APP_SIZE / BL_FLASH_PAGE_SIZE) >> 8);
        bl_send_reply(cmd, seq, BL_ST_OK, extra, 3U);
        break;

    case BL_CMD_BEGIN:
        if (len != 4U)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
            break;
        }
        total_len = bl_le32(payload);
        if ((total_len == 0U) || (total_len > APP_SIZE))
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_RANGE, (const uint8_t *)0, 0U);
            break;
        }
        s_total_len = total_len;
        s_begun = true;
        s_next_offset = 0U;                                 /* 重新 BEGIN 从头开始会话 */
        s_blocks = 0U;
        s_last_len = 0U;
        bl_send_reply(cmd, seq, BL_ST_OK, (const uint8_t *)0, 0U);
        break;

    case BL_CMD_DATA:
        if (!s_begun)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_STATE, (const uint8_t *)0, 0U);
            break;
        }
        if ((len == 0U) || (len > BL_FRAME_MAX_PAYLOAD))
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
            break;
        }

        /* 协议 v2：块必须按顺序发送。SEQ 只承载块数的低 8 位（mod 256 滚动，块数可以超过
         * 255），真实位置由 s_next_offset 跟踪；允许重发“刚写成功的那一块”（同数据重编程，
         * 幂等），其它序号一律拒绝，防止把旧块写进新位置。 */
        if ((seq == (uint8_t)s_blocks) ||
            ((s_blocks != 0U) && (seq == (uint8_t)(s_blocks - 1U))))
        {
            bool erase_first;
            bool retransmit = (seq != (uint8_t)s_blocks);

            if (!retransmit)
            {
                if (s_next_offset >= s_total_len)
                {
                    bl_send_reply(cmd, seq, BL_ST_ERR_RANGE, (const uint8_t *)0, 0U);
                    break;
                }
                expected = s_total_len - s_next_offset;
                if (expected > BL_FRAME_MAX_PAYLOAD)
                {
                    expected = BL_FRAME_MAX_PAYLOAD;
                }
                if ((uint32_t)len != expected)
                {
                    bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
                    break;
                }
            }
            else
            {
                len = s_last_len;                           /* 重发：同位置同数据同长度 */
            }

            block_offset = s_next_offset - (retransmit ? s_last_len : 0U);
            erase_first = ((block_offset % BL_FLASH_PAGE_SIZE) == 0U) && !retransmit;
            bl_crypto_xor_stream(block_offset, payload, (uint32_t)len);   /* 密文 → 明文（协议 v3） */
            ferr = bl_flash_write_block(APP_BASE + block_offset, payload, len, erase_first);
            if (ferr == BL_FLASH_OK)
            {
                if (!retransmit)
                {
                    s_last_len = len;
                    s_next_offset += len;
                    s_blocks++;
                }
                bl_send_reply(cmd, seq, BL_ST_OK, (const uint8_t *)0, 0U);
            }
            else if (ferr == BL_FLASH_ERR_PARAM)
            {
                bl_send_reply(cmd, seq, BL_ST_ERR_RANGE, (const uint8_t *)0, 0U);
            }
            else if (ferr == BL_FLASH_ERR_VERIFY)
            {
                bl_send_reply(cmd, seq, BL_ST_ERR_VERIFY, (const uint8_t *)0, 0U);
            }
            else
            {
                bl_send_reply(cmd, seq, BL_ST_ERR_FLASH, (const uint8_t *)0, 0U);
            }
        }
        else
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_RANGE, (const uint8_t *)0, 0U);
        }
        break;

    case BL_CMD_END:
        if (!s_begun)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_STATE, (const uint8_t *)0, 0U);
            break;
        }
        if (len != 8U)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
            break;
        }
        total_len = bl_le32(payload);
        crc_rx = bl_le32(&payload[4]);
        if (total_len != s_total_len)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_RANGE, (const uint8_t *)0, 0U);
            break;
        }
        crc_act = bl_crc32((const uint8_t *)APP_BASE, total_len);
        if (crc_act != crc_rx)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_CRC, (const uint8_t *)0, 0U);
            break;
        }
        if (!bl_flash_app_vectors_ok())
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_IMAGE, (const uint8_t *)0, 0U);
            break;
        }
        if (!bl_flash_commit(total_len, crc_act))
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_FLASH, (const uint8_t *)0, 0U);
            break;
        }
        bl_send_reply(cmd, seq, BL_ST_OK, (const uint8_t *)0, 0U);
        bl_delay_ms(BL_RESET_DELAY_MS);
        NVIC_SystemReset();
        break;

    case BL_CMD_REBOOT:
        if (len != 0U)
        {
            bl_send_reply(cmd, seq, BL_ST_ERR_LEN, (const uint8_t *)0, 0U);
            break;
        }
        bl_send_reply(cmd, seq, BL_ST_OK, (const uint8_t *)0, 0U);
        bl_delay_ms(BL_RESET_DELAY_MS);
        NVIC_SystemReset();
        break;

    default:
        bl_send_reply(cmd, seq, BL_ST_ERR_CMD, (const uint8_t *)0, 0U);
        break;
    }
}

/**
* @brief  升级模式主循环
* @param  idle_return true=空闲超时且应用仍有效时自动复位回应用（仅 485 指令入口传 true）
* @retval 不会返回
* @note   每轮刷新 IWDG（溢出约 4.1 s）：主循环卡死会复位回 Bootloader。
*         空闲超时按“最近一次收到非 PING 的 CRC 正确帧”计时（上位机在线保活 PING 不续命，
*         避免误触进升级模式后设备被保活 PING 永久挂住）；一旦写过应用页，镜像校验不再通过，
*         就不会自动回应用，而是留在升级模式等重传。
*/
void bl_proto_run(bool idle_return)
{
    uint8_t cmd;
    uint8_t seq;
    uint16_t len;
    uint32_t last_activity;

    s_begun = false;
    s_total_len = 0U;
    s_next_offset = 0U;
    s_blocks = 0U;
    s_last_len = 0U;
    last_activity = bl_tick_ms();

    for (;;)
    {
        std_iwdg_refresh();

        if (!bl_recv_frame(&cmd, &seq, &len))
        {
            if (idle_return &&
                ((uint32_t)(bl_tick_ms() - last_activity) >= BL_IDLE_RETURN_MS) &&
                bl_flash_app_valid())
            {
                NVIC_SystemReset();                 /* 镜像仍有效：回到应用 */
            }
            continue;
        }

        /* 保活 PING 不刷新空闲计时：真实升级会话（BEGIN/DATA/END 等）才重置 60 s 空闲超时 */
        if (cmd != BL_CMD_PING)
        {
            last_activity = bl_tick_ms();
        }
        bl_handle(cmd, seq, &s_frame[BL_HEADER_SIZE], len);
    }
}
