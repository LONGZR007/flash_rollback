/**
 * @file    fr_crc16.h
 * @brief   CRC-16/CCITT (KERMIT) 查表实现
 *
 * 参数：
 *   width      = 16
 *   poly       = 0x1021（反射后 0x8408）
 *   init       = 0x0000
 *   refin      = true
 *   refout     = true
 *   xorout     = 0x0000
 *   check      = "123456789" -> 0x2189
 */

#ifndef FR_CRC16_H
#define FR_CRC16_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 初始值（可用于分段累加） */
#define FR_CRC16_INIT   0x0000u

/**
 * @brief  计算 CRC-16/CCITT(KERMIT)
 * @param  crc   上一次的返回值；首次调用传 FR_CRC16_INIT
 * @param  data  数据指针
 * @param  len   数据长度（字节）
 * @return 新的 CRC 值
 * @note   支持分段累加：crc = fr_crc16(crc, p1, n1); crc = fr_crc16(crc, p2, n2);
 *         与一次性计算 fr_crc16(FR_CRC16_INIT, 全部数据) 结果一致。
 */
uint16_t fr_crc16(uint16_t crc, const uint8_t *data, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* FR_CRC16_H */
