/************************************************************************************************/
/**
* @file               bl_proto.h
* @author             2088 Project
* @brief              Bootloader 有线升级协议（自定义帧，RS485 半双工，8N1，
*                     默认波特率见 bl_uart.h 的 BL_UART_BAUD）。上位机实现见 tools/bl_flash.py。
*
*                     ============================ 帧格式 ============================
*                     所有多字节字段为小端。
*
*                       偏移  字段    长度  说明
*                        0    SOF0    1     0xAA
*                        1    SOF1    1     0x55
*                        2    CMD     1     命令（应答 = 请求 CMD | 0x80）
*                        3    SEQ     1     请求：DATA 为页号（0 起），其余 0；
*                                            应答：原样回显请求的 SEQ
*                        4    LEN_L   1     负载字节数低 8 位
*                        5    LEN_H   1     负载字节数高 8 位
*                        6    PAYLOAD LEN   负载
*                        6+LEN CRC_L  1     CRC16 低字节
*                        7+LEN CRC_H  1     CRC16 高字节
*
*                     CRC16 = Modbus CRC16（多项式 0xA001 反射，初值 0xFFFF），
*                     覆盖 CMD 到 PAYLOAD 末尾（不含行首 SOF）。
*                     应答的 PAYLOAD 固定为：STATUS(1 B) + 可选附加数据。
*
*                     ============================ 请求命令 ============================
*                     0x01 PING   LEN=0
*                       应答附加数据 3 B：[PROTO_VER, SLOT_PAGES_L, SLOT_PAGES_H]
*                       SLOT_PAGES = APP_SIZE / 512（本工程 110 页）。用来确认设备在升级模式。
*                     0x02 BEGIN  LEN=4：TOTAL_LEN(u32)，1 ~ APP_SIZE
*                       开始升级会话。不改 Flash（旧记录在写页后自然失配）。
*                     0x03 DATA   SEQ=块号（每块 128 B，从 0 连续编号）
*                       LEN=该块字节数；中间块必须 128，末块为 TOTAL_LEN 余数（1~128）；
*                       负载是 ChaCha20 密文（协议 v3），设备按块偏移解密后写 Flash；
*                       块号 %4==0 的块先擦所在 Flash 页（512 B）再写，其余块只编程；
*                       写入后回读校验。必须按块号顺序发送；重发“刚成功的块”幂等；
*                       跳块/倒回返回 ERR_RANGE。
*                     0x04 END    LEN=8：TOTAL_LEN(u32) + IMAGE_CRC32(u32)
*                       TOTAL_LEN 必须与 BEGIN 一致；Bootloader 重算 [APP_BASE, +LEN)
*                       的 CRC32 并检查向量表，全部通过才写启动记录（提交点），
*                       应答后复位（随后正常启动应用）。失败不改记录，留在升级模式。
*                     0x05 REBOOT LEN=0
*                       应答后复位（放弃/重来；旧应用若仍完整会正常启动）。
*
*                     ============================ 应答 STATUS ============================
*                     0x00 OK         0x01 ERR_CMD    0x02 ERR_LEN    0x03 ERR_RANGE
*                     0x04 ERR_FLASH  0x05 ERR_VERIFY 0x06 ERR_CRC    0x07 ERR_STATE
*                     0x08 ERR_IMAGE  （镜像向量表不合理）
*
**************************************************************************************************
* @attention
* 协议层只用一个静态帧缓冲（约 136 B），同步式一问一答，没有超时重发——
* 重发由上位机负责（等应答超时或收到非 OK 时重发同一帧）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_PROTO_H
#define BL_PROTO_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>

/*-------------------------------------------defines--------------------------------------------*/
#define BL_FRAME_SOF0                   (0xAAU)
#define BL_FRAME_SOF1                   (0x55U)
#define BL_PROTO_VERSION                (3U)        /* PING 应答里的协议版本 */
/* 协议 v3：DATA 负载改为 ChaCha20 密文（密钥见 bl_crypto.h / chacha20.c，与上位机
 * DEFAULT_UPDATE_KEY 一致），设备按块偏移解密后写 Flash；END 的 CRC32 是解密后
 * 明文的 CRC32，口径与上位机一致。 */

/* 协议 v2：DATA 负载上限 128 B。实测 CH340 USB-RS485 对 264/520 B 的长帧会在中部
 * 确定性插入 2 个杂散字节（CRC 失败被静默丢弃，重发同样失败），136 B 帧连续发送无损坏；
 * 因此一块 128 B，一个 Flash 页（512 B）由顺序 4 块组成（块号 %4==0 的块先擦页）。 */
#define BL_FRAME_MAX_PAYLOAD            (128U)
#define BL_FRAME_OVERHEAD               (8U)        /* SOF2 + CMD + SEQ + LEN2 + CRC2 */

/* 仅经 485 指令进入升级模式时：空闲超过此时长（ms，按“最近一次收到非 PING 的 CRC 正确帧”计时，
 * 上位机保活 PING 不刷新）且应用镜像仍有效（还没写过应用页）→ 自动复位回应用，防止误触发后设备停在这里。 */
#define BL_IDLE_RETURN_MS               (60000UL)

#define BL_CMD_PING                     (0x01U)
#define BL_CMD_BEGIN                    (0x02U)
#define BL_CMD_DATA                     (0x03U)
#define BL_CMD_END                      (0x04U)
#define BL_CMD_REBOOT                   (0x05U)
#define BL_RSP_FLAG                     (0x80U)

/* 应答 STATUS（与 bl_proto.h 文件头一致） */
#define BL_ST_OK                        (0x00U)
#define BL_ST_ERR_CMD                   (0x01U)
#define BL_ST_ERR_LEN                   (0x02U)
#define BL_ST_ERR_RANGE                 (0x03U)
#define BL_ST_ERR_FLASH                 (0x04U)
#define BL_ST_ERR_VERIFY                (0x05U)
#define BL_ST_ERR_CRC                   (0x06U)
#define BL_ST_ERR_STATE                 (0x07U)
#define BL_ST_ERR_IMAGE                 (0x08U)

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  升级模式主循环：收帧 → 处理 → 应答，直到 END 提交成功或 REBOOT 后复位
* @param  idle_return true=空闲超时且应用仍有效时自动复位回应用（仅 485 指令入口传 true）
* @retval 不会返回
* @note   主循环每轮刷新 IWDG。
*/
void bl_proto_run(bool idle_return);

#ifdef __cplusplus
}
#endif

#endif /* BL_PROTO_H */
