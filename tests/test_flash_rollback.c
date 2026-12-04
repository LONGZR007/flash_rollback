
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "flash_rollback.h"
#include "fr_crc16.h"

#include "test_util.h"

/* ============================ 测试框架 ============================ */

static int g_checks;
static int g_fails;
static const char *g_case;

#define CASE(name)                 \
    do                             \
    {                              \
        g_case = (name);           \
        printf("[ RUN  ] %s\n", g_case); \
    } while (0)

#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        g_checks++;                                                              \
        if (!(cond))                                                             \
        {                                                                        \
            printf("[FAIL ] %s:%d  %s\n", __FILE__, __LINE__, #cond);            \
            g_fails++;                                                           \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do                                                                           \
    {                                                                            \
        unsigned long _a = (unsigned long)(a);                                   \
        unsigned long _b = (unsigned long)(b);                                   \
        g_checks++;                                                              \
        if (_a != _b)                                                            \
        {                                                                        \
            printf("[FAIL ] %s:%d  %s == 0x%lX, expect 0x%lX\n",                 \
                   __FILE__, __LINE__, #a, _a, _b);                              \
            g_fails++;                                                           \
        }                                                                        \
    } while (0)

/* ============================ 夹具 ============================ */

#define SEC   4096u
#define DEVSZ (32u * 1024u)

/* 与 flash_rollback.c 中的 FR_REC_HEAD_LEN 保持一致 */
#define FR_HDR 32u

typedef struct
{
    tflash_t bk;
    tflash_t dev;
    fr_t fb;
    fr_dev_t devd;
} fixture_t;

static void fx_init(fixture_t *f, uint32_t bk_size)
{
    memset(f, 0, sizeof(*f));
    tflash_init(&f->bk, bk_size, SEC);
    tflash_init(&f->dev, DEVSZ, SEC);

    f->fb.bk.addr = 0;
    f->fb.bk.size = f->bk.size;
    f->fb.bk.section_size = SEC;
    f->fb.bk.erase = tflash_erase;
    f->fb.bk.write = tflash_write;
    f->fb.bk.read = tflash_read;
    f->fb.bk.ctx = &f->bk;

    f->devd.addr = 0;
    f->devd.size = DEVSZ;
    f->devd.section_size = SEC;
    f->devd.erase = tflash_erase;
    f->devd.write = tflash_write;
    f->devd.read = tflash_read;
    f->devd.ctx = &f->dev;

    fr_register(&f->fb, FR_TARGET_0, &f->devd);
}

/* ============================ CRC ============================ */

static void test_crc_vector(void)
{
    const uint8_t v[] = "123456789";

    CASE("crc/vector");
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, v, 9), 0x2189);
}

static void test_crc_null(void)
{
    CASE("crc/null-input");
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, NULL, 0), FR_CRC16_INIT);
    CHECK_EQ(fr_crc16(0x1234, NULL, 0), 0x1234);
}

static void test_crc_chunked(void)
{
    const uint8_t v[] = "123456789";
    uint16_t whole = fr_crc16(FR_CRC16_INIT, v, 9);
    uint16_t part = fr_crc16(fr_crc16(FR_CRC16_INIT, v, 4), v + 4, 5);

    CASE("crc/chunked");
    CHECK_EQ(part, whole);
}

static void test_crc_known_vectors(void)
{
    static const uint8_t zeros[4] = { 0, 0, 0, 0 };
    static const uint8_t abc[3] = { 'a', 'b', 'c' };
    static const uint8_t ffs[4] = { 0xFF, 0xFF, 0xFF, 0xFF };

    CASE("crc/known-vectors");
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, zeros, 0), 0x0000);
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, zeros, 4), 0x0000);
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, abc, 3), 0x58E9);
    CHECK_EQ(fr_crc16(FR_CRC16_INIT, ffs, 4), 0xF399);
}

/* ============================ 基本流程 ============================ */

static void test_unprotect_keeps_data(void)
{
    fixture_t f;
    uint8_t orig[SEC];
    fr_guard_t g;

    CASE("basic/unprotect-keeps-data");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);
    memcpy(orig, f.dev.mem, SEC);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 512);
    CHECK(g.active);
    fr_unprotect(&f.fb, &g);
    CHECK(!g.active);

    /* 应用写入新数据 */
    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, 512, 0x33);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x33);   /* 不应被回滚 */
}

static void test_power_loss_rollback(void)
{
    fixture_t f;
    uint8_t orig[SEC];
    fr_guard_t g;

    CASE("basic/power-loss-rollback");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);
    memcpy(orig, f.dev.mem, SEC);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 512);
    CHECK(g.active);

    /* 模拟掉电：数据被破坏，未 fr_unprotect */
    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0x55);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, orig, SEC) == 0);
}

static void test_rollback_only_once(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("basic/rollback-only-once");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 512);
    fr_unprotect(&f.fb, &g);

    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0x11);

    /* 第一次 init：记录已 fr_unprotect，不应回滚 */
    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x11);

    /* 第二次 init：仍不应回滚 */
    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x11);
}

/* ============================ 扇区对齐 ============================ */

static void test_unaligned_begin(void)
{
    fixture_t f;
    uint8_t orig[SEC];
    fr_guard_t g;

    CASE("align/unaligned-begin");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);
    memcpy(orig, f.dev.mem, SEC);

    /* 1000..1100 落在扇区 0 内 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 1000, 100);
    CHECK(g.active);

    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0xFF);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, orig, SEC) == 0);   /* 整扇区恢复 */
}

static void test_cross_sector(void)
{
    fixture_t f;
    uint8_t orig[2 * SEC];
    fr_guard_t g;

    CASE("align/cross-sector");
    fx_init(&f, 32 * 1024);
    tflash_fill(&f.dev, 0, 2 * SEC, 0xAA);
    memcpy(orig, f.dev.mem, 2 * SEC);

    /* 跨扇区：4000..4200 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 4000, 200);
    CHECK(g.active);

    tflash_erase(&f.dev, 0);
    tflash_erase(&f.dev, SEC);
    tflash_fill(&f.dev, 0, 2 * SEC, 0x00);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, orig, 2 * SEC) == 0);
}

/* ============================ fr_protect_data ============================ */

static void test_data_stores_data(void)
{
    fixture_t f;
    uint8_t data[100];
    fr_guard_t g;

    CASE("data/stores-data");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x11);
    memset(data, 0xAB, sizeof(data));

    g = fr_protect_data(&f.fb, FR_TARGET_0, 1000, sizeof(data), data);
    CHECK(g.active);
    fr_unprotect(&f.fb, &g);

    /* 数据区应为：0x11 * 1000 + 0xAB * 100 + 0x11 * (4096-1100) */
    CHECK_EQ(f.bk.mem[FR_HDR + 0], 0x11);
    CHECK_EQ(f.bk.mem[FR_HDR + 999], 0x11);
    CHECK_EQ(f.bk.mem[FR_HDR + 1000], 0xAB);
    CHECK_EQ(f.bk.mem[FR_HDR + 1099], 0xAB);
    CHECK_EQ(f.bk.mem[FR_HDR + 1100], 0x11);
    CHECK_EQ(f.bk.mem[FR_HDR + 4095], 0x11);
}

static void test_data_rollback_to_data(void)
{
    fixture_t f;
    uint8_t data[100];
    fr_guard_t g;

    CASE("data/rollback-to-data");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x11);
    memset(data, 0xAB, sizeof(data));

    g = fr_protect_data(&f.fb, FR_TARGET_0, 1000, sizeof(data), data);
    CHECK(g.active);

    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0xFF);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[1000], 0xAB);   /* 恢复成 data，而不是 flash 里的值 */
    CHECK_EQ(f.dev.mem[999], 0x11);
    CHECK_EQ(f.dev.mem[1100], 0x11);
}

static void test_data_null_data(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("data/null-data");
    fx_init(&f, 16 * 1024);

    g = fr_protect_data(&f.fb, FR_TARGET_0, 0, 100, NULL);
    CHECK(!g.active);
}

/* ============================ fr_protect_exact ============================ */

static void test_data_exact_stores_data(void)
{
    fixture_t f;
    uint8_t data[100];
    fr_guard_t g;

    CASE("data-exact/stores-data");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x11);
    memset(data, 0xAB, sizeof(data));

    g = fr_protect_exact(&f.fb, FR_TARGET_0, 1000, sizeof(data), data);
    CHECK(g.active);
    fr_unprotect(&f.fb, &g);

    /* 记录里只应有 100 字节数据，没有补齐区 */
    CHECK_EQ(f.bk.mem[FR_HDR + 0], 0xAB);
    CHECK_EQ(f.bk.mem[FR_HDR + 99], 0xAB);

    /* 记录长度 = 头 + 100 + CRC */
    CHECK_EQ(f.bk.mem[8], (uint8_t)(FR_HDR + 100 + 4));
    CHECK_EQ(f.bk.mem[9], 0);
}

static void test_data_exact_rollback_clears_sector(void)
{
    fixture_t f;
    uint8_t data[100];
    fr_guard_t g;

    CASE("data-exact/rollback-clears-sector");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x11);
    memset(data, 0xAB, sizeof(data));

    g = fr_protect_exact(&f.fb, FR_TARGET_0, 1000, sizeof(data), data);
    CHECK(g.active);

    /* 掉电：整扇区被破坏 */
    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0x00);

    CHECK_EQ(fr_init(&f.fb), FR_OK);

    /* 只有 [1000, 1100) 被恢复成 data */
    CHECK_EQ(f.dev.mem[999], 0xFF);
    CHECK_EQ(f.dev.mem[1000], 0xAB);
    CHECK_EQ(f.dev.mem[1099], 0xAB);
    CHECK_EQ(f.dev.mem[1100], 0xFF);
    CHECK_EQ(f.dev.mem[SEC - 1], 0xFF);
}

static void test_data_exact_cross_sector(void)
{
    fixture_t f;
    uint8_t data[200];
    fr_guard_t g;

    CASE("data-exact/cross-sector");
    fx_init(&f, 32 * 1024);
    tflash_fill(&f.dev, 0, DEVSZ, 0x11);
    memset(data, 0xCD, sizeof(data));

    /* 4000..4200 跨两个扇区 */
    g = fr_protect_exact(&f.fb, FR_TARGET_0, 4000, sizeof(data), data);
    CHECK(g.active);

    tflash_erase(&f.dev, 0);
    tflash_erase(&f.dev, SEC);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[3999], 0xFF);
    CHECK_EQ(f.dev.mem[4000], 0xCD);
    CHECK_EQ(f.dev.mem[4095], 0xCD);   /* 第一个扇区的末尾 */
    CHECK_EQ(f.dev.mem[4096], 0xCD);   /* 第二个扇区的开头 */
    CHECK_EQ(f.dev.mem[4199], 0xCD);
    CHECK_EQ(f.dev.mem[4200], 0xFF);
}

static void test_data_exact_null_data(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("data-exact/null-data");
    fx_init(&f, 16 * 1024);

    g = fr_protect_exact(&f.fb, FR_TARGET_0, 0, 100, NULL);
    CHECK(!g.active);
}

/* ============================ 多记录 ============================ */

static void test_multi_records(void)
{
    fixture_t f;
    int i;

    CASE("multi/ten-records");
    fx_init(&f, 32 * 1024);
    tflash_fill(&f.dev, 0, DEVSZ, 0x5A);

    for (i = 0; i < 10; i++)
    {
        fr_guard_t g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
        CHECK(g.active);
        fr_unprotect(&f.fb, &g);
    }

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x5A);
    CHECK_EQ(f.dev.mem[DEVSZ - 1], 0x5A);
}

static void test_wrap_around(void)
{
    fixture_t f;
    int i;

    CASE("multi/wrap-around");
    fx_init(&f, 16 * 1024);     /* 备份区只有 4 个扇区 */
    tflash_fill(&f.dev, 0, DEVSZ, 0x5A);

    /* 每条记录 4096+28 字节，4 条就满，强制走格式化路径 */
    for (i = 0; i < 30; i++)
    {
        fr_guard_t g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
        CHECK(g.active);
        fr_unprotect(&f.fb, &g);
    }

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x5A);
}

static void test_two_targets(void)
{
    fixture_t f;
    tflash_t d2;
    fr_dev_t d2d;
    uint8_t o1[SEC], o2[SEC];
    fr_guard_t g1, g2;

    CASE("multi/two-targets");
    fx_init(&f, 32 * 1024);
    tflash_init(&d2, DEVSZ, SEC);

    d2d.addr = 0;
    d2d.size = DEVSZ;
    d2d.section_size = SEC;
    d2d.erase = tflash_erase;
    d2d.write = tflash_write;
    d2d.read = tflash_read;
    d2d.ctx = &d2;

    CHECK_EQ(fr_register(&f.fb, FR_TARGET_1, &d2d), FR_OK);

    tflash_fill(&f.dev, 0, SEC, 0x01);
    tflash_fill(&d2, 0, SEC, 0x02);
    memcpy(o1, f.dev.mem, SEC);
    memcpy(o2, d2.mem, SEC);

    g1 = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    g2 = fr_protect_flash(&f.fb, FR_TARGET_1, 0, 128);
    CHECK(g1.active);
    CHECK(g2.active);

    tflash_erase(&f.dev, 0);
    tflash_erase(&d2, 0);
    tflash_fill(&f.dev, 0, SEC, 0xEE);
    tflash_fill(&d2, 0, SEC, 0xEE);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, o1, SEC) == 0);
    CHECK(memcmp(d2.mem, o2, SEC) == 0);
}

/* 两次上电用不同的 register 调用次序，旧记录仍须回滚到正确设备 */
static void test_register_order_independent(void)
{
    tflash_t bk;
    tflash_t d1;
    tflash_t d2;
    fr_t fb;
    fr_dev_t bkd;
    fr_dev_t d1d;
    fr_dev_t d2d;
    uint8_t o1[SEC], o2[SEC];
    fr_guard_t g;

    CASE("multi/register-order-independent");
    tflash_init(&bk, 32 * 1024, SEC);
    tflash_init(&d1, DEVSZ, SEC);
    tflash_init(&d2, DEVSZ, SEC);

    memset(&fb, 0, sizeof(fb));
    bkd.addr = 0;
    bkd.size = bk.size;
    bkd.section_size = SEC;
    bkd.erase = tflash_erase;
    bkd.write = tflash_write;
    bkd.read = tflash_read;
    bkd.ctx = &bk;
    fb.bk = bkd;

    d1d.addr = 0;
    d1d.size = DEVSZ;
    d1d.section_size = SEC;
    d1d.erase = tflash_erase;
    d1d.write = tflash_write;
    d1d.read = tflash_read;
    d1d.ctx = &d1;

    d2d = d1d;
    d2d.ctx = &d2;

    tflash_fill(&d1, 0, SEC, 0x11);
    tflash_fill(&d2, 0, SEC, 0x22);
    memcpy(o1, d1.mem, SEC);
    memcpy(o2, d2.mem, SEC);

    /* 第一次上电：按 d2 -> d1 的次序注册，只备份 d1 的 FR_TARGET_0 */
    CHECK_EQ(fr_register(&fb, FR_TARGET_1, &d2d), FR_OK);
    CHECK_EQ(fr_register(&fb, FR_TARGET_0, &d1d), FR_OK);
    g = fr_protect_flash(&fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    tflash_fill(&d1, 0, SEC, 0xEE);
    tflash_fill(&d2, 0, SEC, 0xEE);

    /* 第二次上电：按 d1 -> d2 的相反次序注册，索引不变 */
    memset(&fb, 0, sizeof(fb));
    fb.bk = bkd;
    CHECK_EQ(fr_register(&fb, FR_TARGET_0, &d1d), FR_OK);
    CHECK_EQ(fr_register(&fb, FR_TARGET_1, &d2d), FR_OK);
    CHECK_EQ(fr_init(&fb), FR_OK);

    CHECK(memcmp(d1.mem, o1, SEC) == 0);   /* d1 被回滚 */
    CHECK(memcmp(d2.mem, o2, SEC) != 0);   /* d2 未被误写 */
}

/* ============================ 参数与错误 ============================ */

static void test_invalid_args(void)
{
    fixture_t f;
    tflash_t other;
    fr_dev_t otherd;
    fr_guard_t g;

    CASE("error/invalid-args");
    fx_init(&f, 16 * 1024);
    tflash_init(&other, DEVSZ, SEC);

    otherd.addr = 0;
    otherd.size = DEVSZ;
    otherd.section_size = SEC;
    otherd.erase = tflash_erase;
    otherd.write = tflash_write;
    otherd.read = tflash_read;
    otherd.ctx = &other;

    /* 未注册设备 */
    g = fr_protect_flash(&f.fb, FR_TARGET_2, 0, 128);
    CHECK(!g.active);

    /* len == 0 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 0);
    CHECK(!g.active);

    /* 越界 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, DEVSZ - 10, 100);
    CHECK(!g.active);

    /* fr_unprotect 传 NULL 应安全 */
    fr_unprotect(&f.fb, NULL);

    /* 对未生效的 guard 再 fr_unprotect 应安全 */
    g.active = 0;
    g.rec_off = -1;
    fr_unprotect(&f.fb, &g);
}

static void test_register_dup(void)
{
    fixture_t f;

    CASE("error/register-duplicate");
    fx_init(&f, 16 * 1024);
    /* fx_init 里已经注册过 devd，重复注册应返回 OK */
    CHECK_EQ(fr_register(&f.fb, FR_TARGET_0, &f.devd), FR_OK);
}

/* ============================ 日志上下文 ============================ */

static int g_log_calls;
static int g_log_level;
static void *g_log_user;
static int g_log_marker;

static void test_log_cb(void *user, int level, const char *fmt, ...)
{
    (void)fmt;
    g_log_calls++;
    g_log_level = level;
    g_log_user = user;
}

static void test_log_context(void)
{
    fixture_t f;
    int marker;

    CASE("log/user-context");
    fx_init(&f, 16 * 1024);

    g_log_calls = 0;
    g_log_level = -1;
    g_log_user = NULL;

    f.fb.log = test_log_cb;
    f.fb.log_user = &marker;

    /* 触发一条 INFO 日志（格式化备份区） */
    CHECK_EQ(fr_format(&f.fb), FR_OK);

    CHECK(g_log_calls > 0);
    CHECK_EQ(g_log_level, FR_LOG_INFO);
    CHECK(g_log_user == &marker);

    /* 未设置 log 时不应崩溃 */
    f.fb.log = NULL;
    f.fb.log_user = NULL;
    CHECK_EQ(fr_format(&f.fb), FR_OK);
}

static void test_log_context_null_user(void)
{
    fixture_t f;

    CASE("log/null-user");
    fx_init(&f, 16 * 1024);

    g_log_calls = 0;
    g_log_user = (void *)&g_log_marker;

    f.fb.log = test_log_cb;
    f.fb.log_user = NULL;

    CHECK_EQ(fr_format(&f.fb), FR_OK);
    CHECK(g_log_calls > 0);
    CHECK(g_log_user == NULL);
}

static void test_register_invalid_id(void)
{
    fixture_t f;
    tflash_t other;
    fr_dev_t otherd;

    CASE("error/register-invalid-id");
    fx_init(&f, 16 * 1024);
    tflash_init(&other, SEC, SEC);

    otherd.addr = 0;
    otherd.size = SEC;
    otherd.section_size = SEC;
    otherd.erase = tflash_erase;
    otherd.write = tflash_write;
    otherd.read = tflash_read;
    otherd.ctx = &other;

    /* 索引越界 */
    CHECK_EQ(fr_register(&f.fb, FR_TARGET_COUNT, &otherd), FR_ERR_PARAM);
    CHECK_EQ(fr_register(&f.fb, (fr_target_t)-1, &otherd), FR_ERR_PARAM);

    /* 同索引换设备：覆盖旧映射，仍返回 OK */
    CHECK_EQ(fr_register(&f.fb, FR_TARGET_1, &otherd), FR_OK);
    CHECK(f.fb.targets[FR_TARGET_1] == &otherd);

    /* 覆盖后原设备仍注册在 FR_TARGET_0 上，不受影响 */
    CHECK(f.fb.targets[FR_TARGET_0] == &f.devd);
}

static void test_no_space(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("error/no-space");
    /* 备份区 1 个扇区，装不下 1 扇区数据 + 头尾 */
    fx_init(&f, SEC);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
    CHECK(!g.active);
}

static void test_io_failure(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("error/io-failure");
    fx_init(&f, 16 * 1024);

    /* 写备份区失败 -> fr_protect_flash 失败 */
    f.bk.fail_write = 1;
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(!g.active);
    f.bk.fail_write = 0;

    /* 读目标 flash 失败 -> fr_protect_flash 失败 */
    f.dev.fail_read = 1;
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(!g.active);
    f.dev.fail_read = 0;

    /* 读备份区失败 -> fr_protect_flash 失败 */
    f.bk.fail_read = 1;
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(!g.active);
    f.bk.fail_read = 0;
}

static void test_unprotect_failure_reported(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("error/unprotect-failure");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    /* 解除保护时写失败必须报错，不能静默吞掉 */
    f.bk.fail_write = 1;
    CHECK_EQ(fr_unprotect(&f.fb, &g), FR_ERR_IO);
    f.bk.fail_write = 0;
    CHECK(!g.active);

    /* 记录仍是 PROTECT，下次上电应回滚 */
    tflash_erase(&f.dev, 0);
    tflash_fill(&f.dev, 0, SEC, 0x55);
    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0xAA);
}

static void test_init_reports_recover_failure(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("error/init-reports-recover-failure");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    /* 回滚时擦除失败，init 必须把错误返回给调用方 */
    f.dev.fail_erase = 1;
    CHECK_EQ(fr_init(&f.fb), FR_ERR_IO);
    f.dev.fail_erase = 0;
}

static void test_recover_out_of_range(void)
{
    fixture_t f;
    uint8_t hdr[FR_HDR];
    uint16_t crc;
    fr_guard_t g;

    CASE("damage/recover-out-of-range");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0xAA);

    /* 先正常备份，拿到一条合法记录 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    /* 把记录里的 start 改成一个越界值，并重算头部 CRC，
     * 模拟备份区被破坏后出现「头合法但地址越界」的记录 */
    memcpy(hdr, f.bk.mem, FR_HDR);
    hdr[16] = 0xF0;
    hdr[17] = 0xFF;
    hdr[18] = 0xFF;
    hdr[19] = 0xFF;
    crc = fr_crc16(FR_CRC16_INIT, hdr, 24);
    hdr[24] = (uint8_t)crc;
    hdr[25] = (uint8_t)(crc >> 8);
    memcpy(f.bk.mem, hdr, FR_HDR);
    /* init 不应越界擦写目标设备 */
    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0xAA);
    CHECK_EQ(f.dev.mem[SEC - 1], 0xAA);
}

/* ============================ 损坏恢复 ============================ */

static void test_damaged_header(void)
{
    fixture_t f;
    uint8_t orig[SEC];
    fr_guard_t g;

    CASE("damage/damaged-header");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x77);
    memcpy(orig, f.dev.mem, SEC);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
    fr_unprotect(&f.fb, &g);

    /* 破坏头部标识 */
    f.bk.mem[0] = 0x00;

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, orig, SEC) == 0);   /* 不应回滚 */
}

static void test_damaged_data(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("damage/damaged-data");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x77);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 512);
    CHECK(g.active);

    /* 破坏备份数据区（数据 CRC 会失败） */
    f.bk.mem[FR_HDR + 10] ^= 0xFF;

    /* 掉电后 init：数据损坏，应丢弃记录而不是写坏数据 */
    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK_EQ(f.dev.mem[0], 0x77);
}

static void test_many_damaged(void)
{
    fixture_t f;
    int i;

    CASE("damage/many-damaged");
    fx_init(&f, 16 * 1024);

    /* 整片备份区写成垃圾 */
    for (i = 0; i < (int)f.bk.size; i += 24)
    {
        f.bk.mem[i] = 0x12;
    }

    CHECK_EQ(fr_init(&f.fb), FR_OK);

    /* 首条 DAMAGE 即格式化，备份区应被擦干净 */
    CHECK_EQ(f.bk.mem[0], 0xFF);

    /* 格式化后应能正常备份 */
    {
        fr_guard_t g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
        CHECK(g.active);
        fr_unprotect(&f.fb, &g);
    }
}

static void test_find_idle_formats_on_damage(void)
{
    fixture_t f;
    uint8_t orig[SEC];
    fr_guard_t g;

    CASE("damage/find-idle-formats");
    fx_init(&f, 16 * 1024);
    tflash_fill(&f.dev, 0, SEC, 0x77);
    memcpy(orig, f.dev.mem, SEC);

    /* 一条仍处于 PROTECT 的备份（掉电场景） */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
    CHECK(g.active);
    /* 不调用 fr_unprotect：模拟掉电后记录仍为 PROTECT */

    /* 把记录头里的长度字段写坏，使头部 CRC 失配，判为 DAMAGE */
    f.bk.mem[8] ^= 0xFF;

    /* 下一次 protect 遇到 DAMAGE 应格式化而不是在 payload 中间继续写 */
    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, SEC);
    CHECK(g.active);
    CHECK_EQ(g.rec_off, 0);     /* 格式化后从头写 */
    fr_unprotect(&f.fb, &g);

    CHECK_EQ(fr_init(&f.fb), FR_OK);
    CHECK(memcmp(f.dev.mem, orig, SEC) == 0);
}

static void test_format(void)
{
    fixture_t f;

    CASE("damage/format");
    fx_init(&f, 16 * 1024);
    memset(f.bk.mem, 0x00, f.bk.size);

    CHECK_EQ(fr_format(&f.fb), FR_OK);
    CHECK_EQ(f.bk.mem[0], 0xFF);
    CHECK_EQ(f.bk.mem[f.bk.size - 1], 0xFF);
}

/* ============================ 解除保护时序 ============================ */

static void test_unprotect_marks_flag(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("unprotect/marks-flag");
    fx_init(&f, 16 * 1024);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);
    CHECK_EQ(g.rec_off, 0);

    fr_unprotect(&f.fb, &g);

    /* unprotect 字应被写入（偏移 28），protect 字保持不变（偏移 4） */
    CHECK_EQ(f.bk.mem[28], 0xD7);
    CHECK_EQ(f.bk.mem[29], 0x84);
    CHECK_EQ(f.bk.mem[30], 0x2E);
    CHECK_EQ(f.bk.mem[31], 0x6C);
}

static void test_protect_writes_protect_first(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("protect/writes-protect-first");
    fx_init(&f, 16 * 1024);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    /* protect 字已写入（偏移 4） */
    CHECK_EQ(f.bk.mem[4], 0x1F);
    CHECK_EQ(f.bk.mem[5], 0x6B);
    CHECK_EQ(f.bk.mem[6], 0xD9);
    CHECK_EQ(f.bk.mem[7], 0xA3);

    /* unprotect 字仍是擦除态（偏移 28） */
    CHECK_EQ(f.bk.mem[28], 0xFF);
    CHECK_EQ(f.bk.mem[29], 0xFF);
    CHECK_EQ(f.bk.mem[30], 0xFF);
    CHECK_EQ(f.bk.mem[31], 0xFF);

    fr_unprotect(&f.fb, &g);

    /* 解除保护后 protect 字不受影响 */
    CHECK_EQ(f.bk.mem[4], 0x1F);
    CHECK_EQ(f.bk.mem[5], 0x6B);
    CHECK_EQ(f.bk.mem[6], 0xD9);
    CHECK_EQ(f.bk.mem[7], 0xA3);
}

static void test_unprotect_single_word_write(void)
{
    fixture_t f;
    fr_guard_t g;
    uint8_t hdr_before[FR_HDR];
    int writes_before;

    CASE("unprotect/single-word-write");
    fx_init(&f, 16 * 1024);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    memcpy(hdr_before, f.bk.mem, FR_HDR);
    writes_before = f.bk.writes;

    fr_unprotect(&f.fb, &g);

    /* 解除保护只写一次，且正好 4 字节 */
    CHECK_EQ(f.bk.writes - writes_before, 1);

    /* 除 unprotect 字外的所有头部字节都不变（含 CRC） */
    CHECK(memcmp(hdr_before, f.bk.mem, 28) == 0);

    /* unprotect 字是全新的值，protect 字保持不变 */
    CHECK_EQ(f.bk.mem[28], 0xD7);
    CHECK_EQ(f.bk.mem[4], 0x1F);
}

static void test_unprotect_not_affected_by_damaged_crc(void)
{
    fixture_t f;
    fr_guard_t g;

    CASE("unprotect/ignores-damaged-crc");
    fx_init(&f, 16 * 1024);

    g = fr_protect_flash(&f.fb, FR_TARGET_0, 0, 128);
    CHECK(g.active);

    /* 破坏头部 CRC：解除保护不应读取或重算它 */
    f.bk.mem[24] ^= 0xFF;

    CHECK_EQ(fr_unprotect(&f.fb, &g), FR_OK);

    /* unprotect 字仍然写成功，记录被判为 UNPROTECT */
    CHECK_EQ(f.bk.mem[28], 0xD7);
    CHECK_EQ(f.bk.mem[29], 0x84);
    CHECK_EQ(f.bk.mem[30], 0x2E);
    CHECK_EQ(f.bk.mem[31], 0x6C);
}

/* ============================ main ============================ */

typedef void (*test_fn)(void);

static const struct
{
    const char *name;
    test_fn fn;
} g_tests[] = {
    { "crc/vector",                  test_crc_vector },
    { "crc/null-input",              test_crc_null },
    { "crc/chunked",                 test_crc_chunked },
    { "crc/known-vectors",           test_crc_known_vectors },
    { "basic/unprotect-keeps-data",     test_unprotect_keeps_data },
    { "basic/power-loss-rollback",   test_power_loss_rollback },
    { "basic/rollback-only-once",    test_rollback_only_once },
    { "align/unaligned-begin",       test_unaligned_begin },
    { "align/cross-sector",          test_cross_sector },
    { "data/stores-data",             test_data_stores_data },
    { "data/rollback-to-data",        test_data_rollback_to_data },
    { "data/null-data",               test_data_null_data },
    { "data-exact/stores-data",      test_data_exact_stores_data },
    { "data-exact/rollback-clears-sector", test_data_exact_rollback_clears_sector },
    { "data-exact/cross-sector",          test_data_exact_cross_sector },
    { "data-exact/null-data",             test_data_exact_null_data },
    { "multi/ten-records",           test_multi_records },
    { "multi/wrap-around",           test_wrap_around },
    { "multi/two-targets",           test_two_targets },
    { "multi/register-order-independent", test_register_order_independent },
    { "error/invalid-args",          test_invalid_args },
    { "error/register-duplicate",    test_register_dup },
    { "log/user-context",            test_log_context },
    { "log/null-user",               test_log_context_null_user },
    { "error/register-invalid-id",   test_register_invalid_id },
    { "error/no-space",              test_no_space },
    { "error/io-failure",            test_io_failure },
    { "error/unprotect-failure",        test_unprotect_failure_reported },
    { "error/init-reports-recover-failure", test_init_reports_recover_failure },
    { "damage/recover-out-of-range", test_recover_out_of_range },
    { "damage/damaged-header",       test_damaged_header },
    { "damage/damaged-data",         test_damaged_data },
    { "damage/many-damaged",         test_many_damaged },
    { "damage/find-idle-formats",    test_find_idle_formats_on_damage },
    { "damage/format",               test_format },
    { "unprotect/marks-flag",        test_unprotect_marks_flag },
    { "protect/writes-protect-first",   test_protect_writes_protect_first },
    { "unprotect/single-word-write",    test_unprotect_single_word_write },
    { "unprotect/ignores-damaged-crc",  test_unprotect_not_affected_by_damaged_crc },
};

int main(void)
{
    unsigned i;
    int n = (int)(sizeof(g_tests) / sizeof(g_tests[0]));

    printf("flash_rollback unit tests (%d cases)\n", n);
    printf("----------------------------------------\n");

    for (i = 0; i < sizeof(g_tests) / sizeof(g_tests[0]); i++)
    {
        g_tests[i].fn();
    }

    printf("----------------------------------------\n");
    printf("%d checks, %d failed\n", g_checks, g_fails);

    if (g_fails)
    {
        printf("RESULT: FAILED\n");
        return 1;
    }

    printf("RESULT: PASSED\n");
    return 0;
}
