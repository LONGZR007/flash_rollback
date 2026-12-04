/**
 * @file    port_stm32.c
 * @brief   STM32 HAL 移植示例
 *
 * 本文件是**示意代码**，用 #if 0 包住，不参与编译。
 * 复制到你的工程里、去掉 #if 0、按实际芯片修改即可。
 *
 * 库对 write 回调的要求（见 README「移植」）：
 *   - write 只做编程，不做擦除，只能把 1 写成 0
 *   - 单次调用要么全部成功，要么完全未编程
 *   - erase 擦除 addr 所在的整个扇区，擦除后为 0xFF
 *   - 返回值 0 表示成功
 */

#if 0

#include <string.h>

#include "stm32f4xx_hal.h"
#include "flash_rollback.h"

/* ------------------------------------------------------------------ */
/* 扇区映射                                                            */
/*                                                                     */
/* STM32F4 的扇区大小不统一（16K/64K/128K 混合），不能简单用          */
/* (addr - base) / 4096 计算。这里按芯片实际布局建一张表。            */
/* 下面的表对应 STM32F407，其他型号请查参考手册 RM0090 第 3 章。       */
/* ------------------------------------------------------------------ */

#define FLASH_BASE_ADDR   0x08000000u

typedef struct
{
    uint32_t start;     /* 扇区起始绝对地址 */
    uint32_t size;      /* 扇区大小 */
} flash_sector_t;

static const flash_sector_t s_sectors[] =
{
    { 0x08000000u, 16u * 1024u },   /* sector 0  */
    { 0x08004000u, 16u * 1024u },   /* sector 1  */
    { 0x08008000u, 16u * 1024u },   /* sector 2  */
    { 0x0800C000u, 16u * 1024u },   /* sector 3  */
    { 0x08010000u, 64u * 1024u },   /* sector 4  */
    { 0x08020000u, 128u * 1024u },  /* sector 5  */
    { 0x08040000u, 128u * 1024u },  /* sector 6  */
    { 0x08060000u, 128u * 1024u },  /* sector 7  */
    { 0x08080000u, 128u * 1024u },  /* sector 8  */
    { 0x080A0000u, 128u * 1024u },  /* sector 9  */
    { 0x080C0000u, 128u * 1024u },  /* sector 10 */
    { 0x080E0000u, 128u * 1024u },  /* sector 11 */
};

#define FLASH_SECTOR_COUNT (sizeof(s_sectors) / sizeof(s_sectors[0]))

/** 查找 addr 所在的扇区号，找不到返回 -1 */
static int stm32_find_sector(uint32_t addr)
{
    uint32_t i;

    for (i = 0; i < FLASH_SECTOR_COUNT; i++)
    {
        if (addr >= s_sectors[i].start &&
            addr < s_sectors[i].start + s_sectors[i].size)
        {
            return (int)i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* 三个回调                                                            */
/* ------------------------------------------------------------------ */

static int stm32_flash_erase(void *ctx, uint32_t addr)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t err = 0;
    int sector;

    (void)ctx;

    sector = stm32_find_sector(addr);
    if (sector < 0)
    {
        return -1;
    }

    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.Sector       = (uint32_t)sector;
    erase.NbSectors    = 1;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    HAL_FLASH_Unlock();
    if (HAL_FLASHEx_Erase(&erase, &err) != HAL_OK)
    {
        HAL_FLASH_Lock();
        return -1;
    }
    HAL_FLASH_Lock();
    return 0;
}

/**
 * @brief 写入数据
 *
 * STM32F4 的编程单位是 32 位字。库会以任意长度、任意对齐调用本函数
 * （例如 2 字节的 invalid_crc），所以这里必须先读-改-写对齐到字：
 * 读取目标字 → 合并新数据 → 编程整个字。
 *
 * 注意：这里假设目标区域已擦除（库保证），读-改-写只是为了
 * 处理非对齐/非字长调用，不会破坏已写入的其他字节。
 */
static int stm32_flash_write(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t pos = 0;

    (void)ctx;

    HAL_FLASH_Unlock();

    while (pos < len)
    {
        uint32_t word_addr = (addr + pos) & ~3u;
        uint32_t offset    = (addr + pos) - word_addr;
        uint32_t word;
        uint32_t n;

        /* 读回整个字（NOR flash 可直接读） */
        memcpy(&word, (const void *)word_addr, 4);

        n = 4 - offset;
        if (n > len - pos)
        {
            n = len - pos;
        }
        memcpy((uint8_t *)&word + offset, buf + pos, n);

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, word_addr, word) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return -1;
        }

        pos += n;
    }

    HAL_FLASH_Lock();
    return 0;
}

static int stm32_flash_read(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    memcpy(buf, (const void *)addr, len);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 组装成 fr_dev_t                                               */
/* ------------------------------------------------------------------ */

/**
 * @brief 用一段 flash 区域构造 fr_dev_t
 * @param base         区域起始绝对地址
 * @param size         区域大小
 * @param section_size 该区域内**实际扇区大小**
 *
 * 重要：section_size 必须等于区域内真实的擦除粒度。
 * 库会按它做区间对齐、按它步进擦除；如果填得比实际扇区小，
 * 擦除会波及备份范围之外的字节；填得比实际扇区大，则会漏擦。
 * 因此 protected 区域必须位于**扇区大小一致**的范围内
 * （例如 STM32F4 的 sector 0~3 都是 16K），
 * 且 base 必须落在扇区边界上。
 */
fr_dev_t stm32_make_dev(uint32_t base, uint32_t size, uint32_t section_size)
{
    fr_dev_t d;

    d.addr         = base;
    d.size         = size;
    d.section_size = section_size;
    d.erase        = stm32_flash_erase;
    d.write        = stm32_flash_write;
    d.read         = stm32_flash_read;
    d.ctx          = 0;
    return d;
}

/* ------------------------------------------------------------------ */
/* 用法示意                                                            */
/* ------------------------------------------------------------------ */
#if 0
/* 把 sector 2 作为备份区、sector 3 作为数据区（都是 16K） */
fr_dev_t bk_dev   = stm32_make_dev(0x08008000u, 16u * 1024u, 16u * 1024u);
fr_dev_t data_dev = stm32_make_dev(0x0800C000u, 16u * 1024u, 16u * 1024u);
#endif

#endif /* 0 */
