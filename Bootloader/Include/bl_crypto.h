/************************************************************************************************/
/**
* @file               bl_crypto.h
* @author             2088 Project
* @brief              升级镜像流加密（协议 v3）：ChaCha20。
*                     密钥/nonce 编译进 Bootloader（见 chacha20.c），上位机 tools/bl_flash.py
*                     的 DEFAULT_UPDATE_KEY/DEFAULT_UPDATE_NONCE 必须与之一致；换钥要两端同步并重烧 Bootloader。
*
*                     镜像整体作为一条密文流：64 B 为一个 ChaCha 块，块计数 = 镜像偏移 / 64，
*                     同一偏移永远得到同一密钥流——因此重发、从头重刷天然幂等。
*                     注意边界：这只保护"升级文件/传输线"两段；已售设备的 Flash 保护要靠产线
*                     RDP1，防伪造固件要 HMAC/签名，都不在加密范围内。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_CRYPTO_H
#define BL_CRYPTO_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdint.h>

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  用 ChaCha20 密钥流对缓冲区做原地异或（加密/解密是同一函数）
* @param  offset 在镜像密文流中的字节偏移（决定 ChaCha 块计数与块内跳过字节数）
* @param  buf    缓冲区（原地修改）
* @param  len    字节数
* @retval 无
*/
void bl_crypto_xor_stream(uint32_t offset, uint8_t *buf, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* BL_CRYPTO_H */
