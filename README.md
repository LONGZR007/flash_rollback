# flash_rollback

掉电安全的 Flash 数据备份库，用于 MCU 上保护关键配置不被写坏。

[![tests](https://img.shields.io/badge/tests-passing-brightgreen)](#测试)
[![C99](https://img.shields.io/badge/C-99-blue)](#)
[![license](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

---

## 为什么需要它

在 MCU 上修改 Flash 里的一小块数据，通常要「擦除扇区 → 写入新数据」。如果在这两步之间掉电，数据就永久损坏了。

`flash_rollback` 的做法是：**改动之前，先把原扇区完整备份到另一块区域；写成功后再把记录标记为 UNPROTECT。上电时如果发现记录仍为 PROTECT，自动把原数据写回。**

```
   正常流程                      掉电流程
   ─────────                     ─────────
   protect ── 备份原扇区 ──┐      protect ── 备份原扇区 ──┐
           ── 擦除 ────────┤              ── 擦除 ────────┤
           ── 写入新数据 ──┤              ── ✗ 掉电 ──────┘
   unprotect ── 标记 UNPROTECT ┘      上电 → 发现记录仍为 PROTECT → 写回原数据 ✅
```

## 特性

- **零依赖** — 只依赖 `<stdint.h>` / `<stddef.h>`，不调用任何 libc 函数
- **零动态分配** — 所有缓冲区在结构体里静态分配
- **可移植** — 纯 C99，已验证 ARM Cortex-M0/M4、x86、x86-64
- **代码小** — `-Os` 下约 2.2 KB
- **可注入** — flash 读写擦除、日志全部是回调，适配任何平台
- **掉电安全** — 独立的状态字 + 单次 4 字节写完成解除保护

## 快速开始

```c
#include "flash_rollback.h"

static fr_t    g_backup;
static fr_dev_t g_data_dev;

void app_init(void)
{
    /* 1. 备份区（通常是一块独立的 flash 区域） */
    g_backup.bk.addr         = 0x00100000;
    g_backup.bk.size         = 0x00004000;   /* 16 KB */
    g_backup.bk.section_size = 4096;
    g_backup.bk.erase        = my_flash_erase;
    g_backup.bk.write        = my_flash_write;
    g_backup.bk.read         = my_flash_read;
    g_backup.bk.ctx          = NULL;

    /* 2. 被保护的数据区 */
    g_data_dev.addr         = 0x00000000;
    g_data_dev.size         = 0x00010000;
    g_data_dev.section_size = 4096;
    g_data_dev.erase        = my_flash_erase;
    g_data_dev.write        = my_flash_write;
    g_data_dev.read         = my_flash_read;
    g_data_dev.ctx          = NULL;

    fr_register(&g_backup, FR_TARGET_0, &g_data_dev);

    /* 3. 上电时回滚仍处于 PROTECT 的备份 */
    fr_init(&g_backup);
}

void save_config(const config_t *cfg)
{
    /* 4. 改数据前先建备份点，成功后自动解除保护 */
    FR_PROTECT_FLASH(&g_backup, FR_TARGET_0, CONFIG_ADDR, sizeof(*cfg))
    {
        my_flash_erase(CONFIG_ADDR);
        my_flash_write(CONFIG_ADDR, cfg, sizeof(*cfg));
    }
}
```

## API

### 初始化

| 函数 | 说明 |
|---|---|
| `fr_register(bk, id, dev)` | 把被保护设备注册到指定索引 `id`，返回 `FR_OK` / 错误码 |
| `fr_init(bk)` | 上电时调用，回滚所有仍处于 PROTECT 的备份 |
| `fr_format(bk)` | 擦除整个备份区 |

> 设备用 `fr_target_t` 索引标识（`FR_TARGET_0` … `FR_TARGET_7`），记录头只保存
> 这个索引，不保存设备指针或地址，也不依赖 `fr_register()` 的调用次序。
> 只要索引对应的设备不变，调整注册顺序或新增设备都不会影响旧记录的回滚。
> 索引的数值已写入备份记录：可以给枚举项改名以表达业务含义，但不要改动其数值。

### 设备索引

`fr_target_t` 预置了 8 个备用槽位，`FR_MAX_TARGETS` 就是枚举最后一项：

```c
fr_register(&g_backup, FR_TARGET_0, &g_data_dev);   /* 主数据区 */
fr_register(&g_backup, FR_TARGET_1, &g_log_dev);    /* 日志区 */

g = fr_protect_flash(&g_backup, FR_TARGET_0, CONFIG_ADDR, sizeof(cfg));
```

可以在头文件里把 `FR_TARGET_0` 等改名为业务名称，但不要改变它们的数值——
已写入的备份记录依赖该数值找到设备。

### 日志

`fr_t.log` 和 `fr_t.log_user` 都是可选的：

```c
static void my_log(void *user, int level, const char *fmt, ...)
{
    /* user 就是 log_user，可用来区分实例 */
}

g_backup.log      = my_log;
g_backup.log_user = &g_backup;   /* 原样透传，可为 NULL */
```

回调在库的临界区内调用，不要在回调里调用本库的 API。

### 建立与解除保护

| 函数 | 说明 |
|---|---|
| `fr_protect_flash(bk, id, addr, len)` | 从 flash 读原始数据备份，按整扇区 |
| `fr_protect_data(bk, id, addr, len, data)` | 用调用方提供的新数据备份，按整扇区 |
| `fr_protect_exact(bk, id, addr, len, data)` | 用调用方提供的新数据备份，只存 `[addr, addr+len)` |
| `fr_unprotect(bk, guard)` | 把记录标记为 UNPROTECT（不再回滚），返回 `FR_OK` / `FR_ERR_IO` |

> **放弃本次保护也调用 `fr_unprotect()`。** fr_protect_flash 之后如果决定不写了，
> 直接 unprotect 即可，目标 flash 保持原样。不调用 unprotect 直接返回的话，
> 记录会保持 PROTECT，下次上电反而会把数据重放回去。

### 便捷宏

| 宏 | 对应函数 | 掉电后 |
|---|---|---|
| `FR_PROTECT_FLASH(bk, id, addr, len)` | `fr_protect_flash` | 回滚到写入前 |
| `FR_PROTECT_DATA(bk, id, addr, len, data)` | `fr_protect_data` | 重放本次写入 |
| `FR_PROTECT_EXACT(bk, id, addr, len, data)` | `fr_protect_exact` | 重放本次写入 |

```c
FR_PROTECT_DATA(&g_backup, FR_TARGET_0, CONFIG_ADDR, sizeof(cfg), &cfg)
{
    my_flash_erase(CONFIG_ADDR);
    my_flash_write(CONFIG_ADDR, &cfg, sizeof(cfg));
}
```

使用注意：

- 展开为 `for` 循环，临界区只执行一次
- **不要用 `break`** —— 会跳过 unprotect，记录保持 PROTECT，下次上电回滚本次写入
- `continue` 实际等价于正常结束，但容易误读，不建议使用
- **fr_protect_flash 失败时临界区不执行**，宏不会报告这件事；需要区分「写了」和「没写」请手动调用
- **fr_unprotect 的返回值被丢弃**，解除保护失败时同样会在下次上电回滚；需要感知请手动调用
- 不要嵌套使用同一个宏，内层的 `_fr_g` 会遮蔽外层

## 错误处理

| 场景 | 行为 |
|---|---|
| `fr_protect_flash` 失败 | 返回 `active == 0`，临界区不执行，数据不会被修改 |
| `fr_unprotect` 失败 | 返回 `FR_ERR_IO`，记录仍是 PROTECT，下次上电回滚本次写入 |
| `fr_init` 回滚失败 | 返回 `FR_ERR_IO`，调用方应视为数据不可信 |
| 备份区出现损坏记录 | 整体格式化，避免在损坏记录的 payload 中间误同步 |

## 三个备份 API 的区别

| | `fr_protect_flash` | `fr_protect_data` | `fr_protect_exact` |
|---|---|---|---|
| 数据来源 | 从目标 flash 读原始数据 | 调用方传入的 `data` | 调用方传入的 `data` |
| 备份范围 | 覆盖的完整扇区 | 覆盖的完整扇区 | 仅 `[addr, addr+len)` |
| 回滚后扇区其他字节 | 保留 | 保留 | 变为 `0xFF` |
| 适用场景 | 通用 | 数据已在 RAM 中，省一次读 | 一个扇区只放一个结构体 |

`fr_protect_flash` 备份的是 flash 中写入前的原始数据：掉电后上电会把这份原始数据写回，等于撤销这次写入。

`fr_protect_data` / `fr_protect_exact` 的 `data` 是**掉电恢复时写回的内容**，通常是即将写入的整份新数据：临界区内掉电后，上电时会把它重新写回，等于重放这次写入。

`fr_protect_exact` 适合「一个扇区里只放一个结构体、每次整体重写」的场景：记录体积最小，回滚时擦除覆盖的扇区后只写回这 `len` 字节。**如果扇区内还有其他需要保留的数据，请用 `fr_protect_data`**，否则回滚后那些数据会丢失。

## 设计要点

### 按整扇区备份

`fr_protect_flash` / `fr_protect_data` 不管 `len` 多小，实际备份的都是覆盖它的**完整扇区**：

```
fr_protect_flash(addr=1000, len=100), sector=4096
  → 备份 [0, 4096) 整个扇区
```

这样回滚时才能整扇区擦除后写回，不会破坏扇区内其他字节。

`fr_protect_exact` 则只备份 `[1000, 1100)` 这 100 字节，回滚时擦除扇区后只写回这 100 字节，扇区其余部分变为 `0xFF`。

### 记录格式

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 4 | head — `0x5A17C3E9` |
| 4 | 4 | protect — fr_protect_flash 写入，此后不变 |
| 8 | 4 | len — 整条记录长度 |
| 12 | 4 | type — 目标设备索引（`fr_target_t`） |
| 16 | 4 | start — 被保护区起始地址 |
| 20 | 4 | mode — 0 扇区对齐 / 1 原样 |
| 24 | 2 | crc — 前 24 字节 CRC |
| 26 | 2 | reserved |
| 28 | 4 | unprotect — fr_unprotect 写入 |
| 32 | … | data |
| len-4 | 4 | crc — 数据区 CRC |

### 保护时序

```
protect   : 写头(protect=0xA3D96B1F) → 写数据 → 写数据CRC
unprotect: 写 unprotect=0x6C2E84D7
```

`protect` 和 `unprotect` 是两个独立的 4 字节字。`protect` 在 fr_protect_flash 写入后永不改变，`unprotect` 在 fr_unprotect 时从擦除态一次性写入。头部 CRC 只覆盖不变字段，因此只需要一份 CRC。fr_unprotect 中途掉电时 `unprotect` 仍是擦除态，记录保持 PROTECT，下次上电多回滚一次（安全方向）。

### 空间管理

- 记录**顺序追加**，不覆盖
- 备份区满 → 整体格式化后从头开始
- 单条记录开销：`32 + data_len + 4` 字节

⚠️ 一条超大备份可能把之前的历史记录挤掉（触发格式化）。

## 配置

设备槽位数由 `inc/flash_rollback.h` 中的 `fr_target_t` 枚举决定：
枚举里预置了 8 个备用索引，`FR_MAX_TARGETS` 自动取枚举最后一项。
需要更多槽位时在枚举中追加成员即可。

另一个可配置项：

| 宏 | 默认 | 说明 |
|---|---|---|
| `FR_SCRATCH_SIZE` | 256 | 内部搬运缓冲区（可 `-DFR_SCRATCH_SIZE=512` 覆盖） |

## 目录结构

```
flash_rollback/
├── inc/                    # 公共头文件
│   ├── flash_rollback.h
│   └── fr_crc16.h
├── src/                    # 实现
│   ├── flash_rollback.c
│   └── fr_crc16.c
├── examples/               # 使用示例
│   ├── example.c
│   └── port_stm32.c        # 移植示例（STM32 HAL 风格）
├── tests/                  # 测试
│   ├── test_flash_rollback.c
│   ├── stress.c
│   ├── smoke.c
│   ├── test_util.h
│   └── run_tests.py
└── docs/
    ├── DESIGN.md
    └── AI_CONTEXT.md
```

## 测试

```bash
python tests/run_tests.py             # 全部
python tests/run_tests.py --quick     # 跳过压力测试和交叉编译
python tests/run_tests.py --stress 100000
```

需要以下任一编译器：

```bash
pip install ziglang     # 推荐：自带 ARM 交叉编译
# 或安装 gcc / clang，或设置 CC 环境变量
```

测试内容：

1. 严格警告编译（`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`）
2. 单元测试 39 个用例（ASan + UBSan）
3. 压力测试（默认 20000 轮随机操作）
4. 示例程序
5. ARM Cortex-M0/M4 交叉编译
6. 头文件自包含性

## 已知限制

- **备份区必须能容纳至少一条完整记录**（对齐模式 `32 + 扇区大小 + 4` 字节，原样模式 `32 + len + 4` 字节）
- **不支持多任务并发** — 需要调用方加锁
- 记录区**顺序写入**，写满后整片擦除再从头开始
- **设备索引的数值必须保持稳定** — 记录保存的是 `fr_target_t` 索引，可以改注册顺序，但不要改动枚举成员对应的数值，也不要在旧记录回滚前把同一索引换绑到别的设备

## 移植

只需实现三个回调：

```c
int my_flash_erase(void *ctx, uint32_t addr);
int my_flash_write(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len);
int my_flash_read (void *ctx, uint32_t addr, uint8_t *buf, uint32_t len);
```

返回值 `0` 表示成功。`ctx` 会原样透传，可用来放设备句柄。

**写回调的约束**：`write` 只做编程、不做擦除，调用方保证目标区域已擦除；只能把 1 写成 0。另外，单次 `write` 调用必须保证要么全部编程成功、要么完全未编程——库的掉电安全依赖「`unprotect` 的 4 字节写入不产生中间值」这一前提。

**对齐约束**：库内部按 4 字节排布记录。记录头固定 32 字节，字段全是 4 字节或 2 字节，记录总长 `32 + data_len + 4`。

- 对齐模式（`fr_protect_flash` / `fr_protect_data`）：`data_len` 已补齐到扇区整数倍，所以记录总长是 4 的倍数，库发起的写操作 `addr`、`len` 基本都是 4 的倍数。
- 原样模式（`fr_protect_exact`）：`addr`、`len` 由调用方给出，库不会补齐。**如果底层 flash 只能按字编程，需要保证 `addr` 和 `len` 是 4 的倍数**，否则后续记录会落在非对齐地址上。
- 库发起的写全部是 4 字节对齐的 4 字节写，包括解除保护时写 `unprotect` 字。

库内部用 `uint8_t` 缓冲区逐字节序列化，不依赖结构体对齐，也不受 CPU 字节序影响。

完整的 STM32 HAL 移植示例见 [`examples/port_stm32.c`](examples/port_stm32.c)（示意代码，扇区映射需按实际芯片调整）。

## License

MIT
