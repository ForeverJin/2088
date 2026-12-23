/*-----------------------------------------------File Info------------------------------------------------
** File Name:               SEGGER_RTT_retarget.c
** Last modified date:      2026.06.22
** Description:             Retarget libc fputc() to SEGGER RTT Channel 0.
**                          AC6 + microLIB: printf() ultimately calls fputc(),
**                          override it here to route output through RTT.
**--------------------------------------------------------------------------------------------------------*/

#include <stdio.h>
#include "SEGGER_RTT.h"

/**
 *  fputc 重定向 — 将标准输出 (printf) 重定向到 SEGGER RTT Channel 0.
 *  使用 SkipNoLock 变体, 适用于不可在 ISR 中加锁的场景;
 *  本项目无 OS 锁, 安全.
 */
int fputc(int c, FILE *stream)
{
    (void)stream;
    SEGGER_RTT_PutCharSkipNoLock(0, (char)c);
    return c;
}
