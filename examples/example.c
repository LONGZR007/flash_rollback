/**
 * @file    example.c
 * @brief   flash_rollback 使用示例
 *
 * 本示例用一块 64 KB 的内存模拟 flash，演示：
 *   1. 如何注册设备
 *   2. 正常写数据（解除保护）
 *   3. 掉电后自动回滚
 *   4. fr_protect_data 的用法
 *
 * 编译运行见 tests/run_tests.py，或：
 *   gcc -Iinc -Itests examples/example.c src/flash_rollback.c src/fr_crc16.c -o example
 */

#include <stdio.h>
#include <string.h>

#include "flash_rollback.h"
#include "test_util.h"

/* ---------------- 硬件相关：真实项目里换成你的 flash 驱动 ---------------- */

#define SECTOR_SIZE   4096u
#define FLASH_SIZE    (64u * 1024u)
#define BK_SIZE       (16u * 1024u)     /* 备份区，独立的一块 */
#define DATA_OFFSET   0u                /* 数据区偏移 */
#define BK_OFFSET     (48u * 1024u)     /* 备份区偏移 */

static tflash_t g_flash;

/* 一个“设备”就是 flash 上的一段连续区域 */
static fr_dev_t make_dev(uint32_t base)
{
    fr_dev_t d;

    d.addr = base;
    d.size = FLASH_SIZE - base;
    d.section_size = SECTOR_SIZE;
    d.erase = tflash_erase;
    d.write = tflash_write;
    d.read = tflash_read;
    d.ctx = &g_flash;
    return d;
}

/* ---------------- 应用数据 ---------------- */

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint8_t  password[16];
    uint8_t  reserved[32];
} app_config_t;

static fr_t g_backup;
static fr_dev_t g_data_dev;   /* 被保护的数据设备 */

/* ---------------- 模拟掉电 ---------------- */

/* 用一个静态变量模拟“这次写入是否掉电”。
 * 真实环境里靠 fr_unprotect 是否执行到来判断。 */
static int g_power_loss;

/**
 * @brief 保存配置到 flash
 *
 * 关键：写之前先让库把原扇区备份下来，写完再 fr_unprotect。
 * 若在两者之间掉电，下次上电 fr_init() 会自动恢复。
 */
static int config_save(const app_config_t *cfg)
{
    uint32_t addr = DATA_OFFSET;
    fr_guard_t g;

    g = fr_protect_flash(&g_backup, FR_TARGET_0, addr, sizeof(*cfg));
    if (!g.active)
    {
        printf("  [WARN] 备份失败，跳过写入以免数据损坏\n");
        return -1;
    }

    /* ---- 临界区：擦除 + 写入 ---- */
    tflash_erase(&g_flash, addr);
    tflash_write(&g_flash, addr, (const uint8_t *)cfg, sizeof(*cfg));

    if (g_power_loss)
    {
        printf("  [!!] 模拟掉电，未 fr_unprotect\n");
        return -1;      /* 不调用 fr_unprotect */
    }

    if (fr_unprotect(&g_backup, &g) != FR_OK)
    {
        printf("  [WARN] fr_unprotect 失败，下次上电将回滚\n");
        return -1;
    }
    return 0;
}

int main(void)
{
    app_config_t cfg;
    fr_dev_t bk_dev;
    fr_dev_t data_dev;
    app_config_t readback;
    uint32_t i;

    printf("=== flash_rollback 示例 ===\n\n");

    /* ---------- 1. 初始化 ---------- */

    tflash_init(&g_flash, FLASH_SIZE, SECTOR_SIZE);

    memset(&g_backup, 0, sizeof(g_backup));

    bk_dev = make_dev(BK_OFFSET);
    g_backup.bk = bk_dev;

    data_dev = make_dev(DATA_OFFSET);
    g_data_dev = data_dev;

    /* 注册被保护的数据设备，返回值即设备编号 */
    if (fr_register(&g_backup, FR_TARGET_0, &g_data_dev) < 0)
    {
        printf("注册失败\n");
        return 1;
    }

    /* 上电初始化：回滚所有未完成的备份 */
    fr_init(&g_backup);
    printf("1. 初始化完成\n\n");

    /* ---------- 2. 正常写入 ---------- */

    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = 0x12345678;
    cfg.version = 1;
    for (i = 0; i < sizeof(cfg.password); i++)
    {
        cfg.password[i] = (uint8_t)('a' + i);
    }

    printf("2. 写入配置 version=%u\n", cfg.version);
    g_power_loss = 0;
    config_save(&cfg);

    memset(&readback, 0, sizeof(readback));
    tflash_read(&g_flash, DATA_OFFSET, (uint8_t *)&readback, sizeof(readback));
    printf("   读回 magic=0x%08X version=%u\n\n",
           readback.magic, readback.version);

    /* ---------- 3. 模拟掉电回滚 ---------- */

    printf("3. 模拟掉电：\n");
    {
        app_config_t bad;

        memset(&bad, 0, sizeof(bad));
        bad.magic = 0xDEADBEEF;
        bad.version = 99;

        g_power_loss = 1;          /* 让 config_save 中途返回 */
        config_save(&bad);

        /* 此时 flash 里是坏数据（0xDEADBEEF），但备份记录还在 */
        tflash_read(&g_flash, DATA_OFFSET, (uint8_t *)&readback, sizeof(readback));
        printf("   掉电后 flash 里 magic=0x%08X（坏数据）\n", readback.magic);
    }

    /* 重新上电 */
    printf("   重新上电，执行 fr_init()...\n");
    fr_init(&g_backup);

    tflash_read(&g_flash, DATA_OFFSET, (uint8_t *)&readback, sizeof(readback));
    printf("   恢复后 magic=0x%08X version=%u %s\n\n",
           readback.magic, readback.version,
           (readback.magic == 0x12345678 && readback.version == 1) ? "[OK]" : "[FAIL]");

    /* ---------- 4. fr_protect_data ---------- */

    printf("4. fr_protect_data 示例（新数据已在 RAM 中）：\n");
    {
        app_config_t updated;
        fr_guard_t g;

        tflash_read(&g_flash, DATA_OFFSET, (uint8_t *)&updated, sizeof(updated));
        updated.version = 2;

        /* 传入即将写入的新数据：若在临界区内掉电，
         * 上电后这份数据会被重新写回，等于重放这次写入。 */
        g = fr_protect_data(&g_backup, FR_TARGET_0,
                                 DATA_OFFSET, sizeof(updated),
                                 (const uint8_t *)&updated);
        if (g.active)
        {
            tflash_erase(&g_flash, DATA_OFFSET);
            tflash_write(&g_flash, DATA_OFFSET,
                         (const uint8_t *)&updated, sizeof(updated));
            fr_unprotect(&g_backup, &g);
        }

        tflash_read(&g_flash, DATA_OFFSET, (uint8_t *)&readback, sizeof(readback));
        printf("   更新后 version=%u %s\n\n",
               readback.version, readback.version == 2 ? "[OK]" : "[FAIL]");
    }

    printf("=== 示例结束 ===\n");
    return 0;
}
