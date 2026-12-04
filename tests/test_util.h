/**
 * @file    test_util.h
 * @brief   测试用的内存 flash 模拟
 *
 * 严格按 flash 语义实现：
 *   - 只能由 1 变 0，写 1 到已写 0 的位会失败
 *   - 擦除按扇区对齐，整扇区变 0xFF
 *   - 越界访问返回错误
 */

#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdint.h>
#include <string.h>

#define TFLASH_MAX_BYTES   (256u * 1024u)

typedef struct
{
    uint8_t  mem[TFLASH_MAX_BYTES];
    uint32_t size;
    uint32_t sec;
    int      erases;
    int      writes;
    int      reads;
    int      fail_erase;    /**< 置 1 后所有擦除失败 */
    int      fail_write;    /**< 置 1 后所有写失败 */
    int      fail_read;     /**< 置 1 后所有读失败 */
} tflash_t;

static inline int tflash_erase(void *ctx, uint32_t addr)
{
    tflash_t *f = ctx;
    uint32_t base, i;

    if (f->fail_erase)
    {
        return -1;
    }
    base = addr - (addr % f->sec);
    if (base >= f->size)
    {
        return -1;
    }
    for (i = base; i < base + f->sec && i < f->size; i++)
    {
        f->mem[i] = 0xFF;
    }
    f->erases++;
    return 0;
}

static inline int tflash_write(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    tflash_t *f = ctx;
    uint32_t i;

    if (f->fail_write || addr + len > f->size)
    {
        return -1;
    }
    for (i = 0; i < len; i++)
    {
        if ((f->mem[addr + i] & buf[i]) != buf[i])
        {
            return -1;      /* 试图把 0 写成 1 */
        }
    }
    for (i = 0; i < len; i++)
    {
        f->mem[addr + i] &= buf[i];
    }
    f->writes++;
    return 0;
}

static inline int tflash_read(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    tflash_t *f = ctx;

    if (f->fail_read || addr + len > f->size)
    {
        return -1;
    }
    memcpy(buf, &f->mem[addr], len);
    f->reads++;
    return 0;
}

static inline void tflash_init(tflash_t *f, uint32_t size, uint32_t sec)
{
    memset(f, 0, sizeof(*f));
    f->size = size;
    f->sec = sec;
    memset(f->mem, 0xFF, size);
}

static inline void tflash_fill(tflash_t *f, uint32_t addr, uint32_t len, uint8_t val)
{
    memset(&f->mem[addr], val, len);
}

#endif /* TEST_UTIL_H */
