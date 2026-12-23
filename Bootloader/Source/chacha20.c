/************************************************************************************************/
/**
* @file               chacha20.c
* @author             2088 Project
* @brief              Bootloader 升级镜像流加密：ChaCha20（RFC 8439 算法）。
*                     固定密钥/nonce，密钥流块计数 = 镜像偏移 / 64；
*                     密钥与 tools/bl_flash.py 的 DEFAULT_UPDATE_KEY 一致，换钥两端同步并重烧 Bootloader。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "bl_crypto.h"

/*-------------------------------------------defines--------------------------------------------*/
#define CHACHA_BLOCK_SIZE               (64U)       /* ChaCha20 输出块大小 */
#define CHACHA_ROUNDS                   (10U)       /* 20 轮 = 10 次"列 + 对角"双轮 */

/*-------------------------------------------variables------------------------------------------*/
/* 升级镜像密钥/nonce（与 tools/bl_flash.py 的 DEFAULT_UPDATE_KEY / DEFAULT_UPDATE_NONCE 一致） */
static const uint8_t s_key[32] = {
    0x9FU, 0x74U, 0x0CU, 0x24U, 0x26U, 0x94U, 0x21U, 0xAFU,
    0xD5U, 0xD3U, 0x8AU, 0x01U, 0x6DU, 0xB4U, 0x2FU, 0x61U,
    0xD5U, 0xB4U, 0xA3U, 0x39U, 0xDDU, 0x36U, 0x5AU, 0xC3U,
    0x05U, 0xB9U, 0xD6U, 0x01U, 0x2BU, 0x3AU, 0xE1U, 0x37U
};
static const uint8_t s_nonce[12] = {
    0x19U, 0x24U, 0x2EU, 0x54U, 0x44U, 0xC9U, 0x28U, 0x63U,
    0xF4U, 0x4AU, 0xDEU, 0xC6U
};

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  按小端读取 32 位字
* @param  p 字节指针
* @retval uint32_t 数值
*/
static uint32_t chacha_load_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/**
* @brief  按小端写出 32 位字
* @param  p 字节指针
* @param  v 数值
* @retval 无
*/
static void chacha_store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/**
* @brief  生成一个 ChaCha20 密钥流块
* @param  counter 块计数（镜像偏移 / 64）
* @param  out     输出 64 字节密钥流
* @retval 无
*/
static void chacha_block(uint32_t counter, uint8_t *out)
{
    uint32_t st[16];
    uint32_t x[16];
    uint32_t i;

    st[0] = 0x61707865UL;
    st[1] = 0x3320646EUL;
    st[2] = 0x79622D32UL;
    st[3] = 0x6B206574UL;
    for (i = 0U; i < 8U; i++)
    {
        st[4U + i] = chacha_load_le32(&s_key[i * 4U]);
    }
    st[12] = counter;
    st[13] = chacha_load_le32(&s_nonce[0]);
    st[14] = chacha_load_le32(&s_nonce[4]);
    st[15] = chacha_load_le32(&s_nonce[8]);

    for (i = 0U; i < 16U; i++)
    {
        x[i] = st[i];
    }

    for (i = 0U; i < CHACHA_ROUNDS; i++)
    {
        /* 列轮 */
        x[0U] += x[4U];  x[12U] ^= x[0U];  x[12U] = (x[12U] << 16) | (x[12U] >> 16);
        x[8U]  += x[12U]; x[4U]  ^= x[8U];  x[4U]  = (x[4U] << 12) | (x[4U] >> 20);
        x[0U]  += x[4U];  x[12U] ^= x[0U];  x[12U] = (x[12U] << 8)  | (x[12U] >> 24);
        x[8U]  += x[12U]; x[4U]  ^= x[8U];  x[4U]  = (x[4U] << 7)   | (x[4U] >> 25);

        x[1U] += x[5U];  x[13U] ^= x[1U];  x[13U] = (x[13U] << 16) | (x[13U] >> 16);
        x[9U] += x[13U]; x[5U]  ^= x[9U];  x[5U]  = (x[5U] << 12) | (x[5U] >> 20);
        x[1U] += x[5U];  x[13U] ^= x[1U];  x[13U] = (x[13U] << 8)  | (x[13U] >> 24);
        x[9U] += x[13U]; x[5U]  ^= x[9U];  x[5U]  = (x[5U] << 7)   | (x[5U] >> 25);

        x[2U] += x[6U];  x[14U] ^= x[2U];  x[14U] = (x[14U] << 16) | (x[14U] >> 16);
        x[10U] += x[14U]; x[6U]  ^= x[10U]; x[6U]  = (x[6U] << 12) | (x[6U] >> 20);
        x[2U] += x[6U];  x[14U] ^= x[2U];  x[14U] = (x[14U] << 8)  | (x[14U] >> 24);
        x[10U] += x[14U]; x[6U]  ^= x[10U]; x[6U]  = (x[6U] << 7)   | (x[6U] >> 25);

        x[3U] += x[7U];  x[15U] ^= x[3U];  x[15U] = (x[15U] << 16) | (x[15U] >> 16);
        x[11U] += x[15U]; x[7U]  ^= x[11U]; x[7U]  = (x[7U] << 12) | (x[7U] >> 20);
        x[3U] += x[7U];  x[15U] ^= x[3U];  x[15U] = (x[15U] << 8)  | (x[15U] >> 24);
        x[11U] += x[15U]; x[7U]  ^= x[11U]; x[7U]  = (x[7U] << 7)   | (x[7U] >> 25);

        /* 对角轮 */
        x[0U] += x[5U];  x[15U] ^= x[0U];  x[15U] = (x[15U] << 16) | (x[15U] >> 16);
        x[10U] += x[15U]; x[5U]  ^= x[10U]; x[5U]  = (x[5U] << 12) | (x[5U] >> 20);
        x[0U] += x[5U];  x[15U] ^= x[0U];  x[15U] = (x[15U] << 8)  | (x[15U] >> 24);
        x[10U] += x[15U]; x[5U]  ^= x[10U]; x[5U]  = (x[5U] << 7)   | (x[5U] >> 25);

        x[1U] += x[6U];  x[12U] ^= x[1U];  x[12U] = (x[12U] << 16) | (x[12U] >> 16);
        x[11U] += x[12U]; x[6U]  ^= x[11U]; x[6U]  = (x[6U] << 12) | (x[6U] >> 20);
        x[1U] += x[6U];  x[12U] ^= x[1U];  x[12U] = (x[12U] << 8)  | (x[12U] >> 24);
        x[11U] += x[12U]; x[6U]  ^= x[11U]; x[6U]  = (x[6U] << 7)   | (x[6U] >> 25);

        x[2U] += x[7U];  x[13U] ^= x[2U];  x[13U] = (x[13U] << 16) | (x[13U] >> 16);
        x[8U]  += x[13U]; x[7U]  ^= x[8U];  x[7U]  = (x[7U] << 12) | (x[7U] >> 20);
        x[2U] += x[7U];  x[13U] ^= x[2U];  x[13U] = (x[13U] << 8)  | (x[13U] >> 24);
        x[8U]  += x[13U]; x[7U]  ^= x[8U];  x[7U]  = (x[7U] << 7)   | (x[7U] >> 25);

        x[3U] += x[4U];  x[14U] ^= x[3U];  x[14U] = (x[14U] << 16) | (x[14U] >> 16);
        x[9U] += x[14U]; x[4U]  ^= x[9U];  x[4U]  = (x[4U] << 12) | (x[4U] >> 20);
        x[3U] += x[4U];  x[14U] ^= x[3U];  x[14U] = (x[14U] << 8)  | (x[14U] >> 24);
        x[9U] += x[14U]; x[4U]  ^= x[9U];  x[4U]  = (x[4U] << 7)   | (x[4U] >> 25);
    }

    for (i = 0U; i < 16U; i++)
    {
        chacha_store_le32(&out[i * 4U], x[i] + st[i]);
    }
}

/**
* @brief  用 ChaCha20 密钥流对缓冲区做原地异或
* @param  offset 在镜像密文流中的字节偏移
* @param  buf    缓冲区
* @param  len    字节数
* @retval 无
*/
void bl_crypto_xor_stream(uint32_t offset, uint8_t *buf, uint32_t len)
{
    uint8_t ks[CHACHA_BLOCK_SIZE];
    uint32_t block_index = offset / CHACHA_BLOCK_SIZE;
    uint32_t skip = offset % CHACHA_BLOCK_SIZE;
    uint32_t i = 0U;

    while (i < len)
    {
        uint32_t j;

        chacha_block(block_index, ks);
        for (j = skip; (j < CHACHA_BLOCK_SIZE) && (i < len); j++)
        {
            buf[i] ^= ks[j];
            i++;
        }
        skip = 0U;
        block_index++;
    }
}
