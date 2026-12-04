# 给 AI 的项目说明

> 这份文档是写给接手这个仓库的 AI 的。人类维护者也值得读，但重点是让 AI 快速建立正确的上下文。

---

## 一句话

`flash_rollback` 是一个 MCU 上用的**掉电安全 flash 备份库**，纯 C99，零依赖，通过三个回调适配任意 flash。

## 当前状态

- 所有测试通过（`python tests/run_tests.py`）
- 已验证 ARM Cortex-M0/M4、x86-32、x86-64
- **还没有在真实硬件上跑过**，只在模拟 flash 上测过
- 还没有发布版本

## 必须遵守的约束

**设备用 `fr_target_t` 索引标识，注册顺序可以自由调整。**

`fr_register(bk, id, dev)` 按索引写入 `bk->targets[id]`，`fr_protect_*(bk, id, ...)` 也传同一个索引。记录头保存的是这个索引（`type`），不保存设备指针或地址，也不保存注册顺序。只要同一个设备每次上电都注册到同一个索引，改变调用次序或新增设备都不会影响旧记录回滚。索引的数值不能改，也不要在旧记录回滚前把同一索引换绑到别的设备。

## 复刻本项目

如果你要从零复刻这个库（或把它的思路移植到别的项目），先读
[`docs/DESIGN.md`](DESIGN.md)。它把实现思路、记录格式和掉电时序都整理清楚了。

## 代码结构

```
inc/flash_rollback.h      公共 API，所有对外符号
inc/fr_crc16.h          CRC-16/CCITT(KERMIT) 查表
src/flash_rollback.c      实现，约 880 行
src/fr_crc16.c          CRC 表（256 项）
```

**只有这 4 个文件属于库本身。** 其它目录都是测试、示例、文档。

## 核心概念（读代码前必看）

### 记录生命周期

```
        fr_protect_*()
              │
              ▼
        ┌─────────────┐
        │ PROTECT     │  ← 掉电在这里 → 下次 init 回滚
        └─────────────┘
              │
              ▼
        fr_unprotect()
              │
              ▼
        ┌─────────────┐
        │ UNPROTECT   │  ← 掉电在这里 → 不处理
        └─────────────┘
```

### 三个关键函数

| 函数 | 位置 | 作用 |
|---|---|---|
| `fr_protect_common()` | `flash_rollback.c:679` | 三个 protect 的公共实现，mode 区分数据源，rec_mode 区分对齐/原样 |
| `fr_recover()` | `flash_rollback.c:465` | 回滚一条 PROTECT 记录 |
| `fr_init()` | `flash_rollback.c:599` | 上电扫描，对每条 PROTECT 调 `fr_recover()` |

### 一个容易踩的坑

`fr_rec_state()` 返回的是 `FR_FLAG_PROTECT` / `FR_FLAG_UNPROTECT` / `FR_FLAG_IDLE` / `FR_FLAG_DAMAGE` 之一，**不是枚举**。所以判断时要写 `==` 比较，不能写 `switch`。

## 测试怎么跑

```bash
pip install ziglang     # 如果还没装
python tests/run_tests.py
```

`run_tests.py` 会自动探测编译器，顺序是 `$CC` → zig → gcc → clang。

测试分 6 步，见脚本里的 `steps` 列表。

### 加新测试

1. 在 `tests/test_flash_rollback.c` 里写一个 `static void test_xxx(void)`
2. 用 `CASE("名字")` 开头
3. 用 `CHECK()` / `CHECK_EQ()` 断言
4. 加进 `g_tests[]` 数组

`CHECK_EQ` 的参数顺序是 `(实际值, 期望值)`，失败时打印 `实际值 == 0x.., expect 0x..`。

### 测试夹具

`fixture_t` 里有两个模拟 flash（`bk` 和 `dev`）和一个 `fr_t`。`fx_init(&f, bk_size)` 会把它们都初始化好并注册。

## 已知问题 / 待办

### 中优先级

1. **空间回收是整片擦除**
   - 记录顺序写入，备份区写满后调用 `fr_format()` 擦掉整个备份区再从 0 开始
   - 可以改成只擦除即将复用的扇区（环形写），减少擦除次数和磨损
   - 注意：现在**不是**「只追加不回收」，空间是会回收的，只是回收粒度是整片

2. **`dev->size` 的语义**
   - 当前是「设备总大小」，为 0 时跳过越界检查
   - 越界检查依赖这个值，语义不清容易误伤
   - 见 `flash_rollback.c:718`

### 低优先级

3. `fr_copy_out()` 的 `mode` 参数实际只用了 `buf != NULL` 判断，可以简化
4. `fr_protect_common()` 里 `type` 用 `0xFFFFFFFF` 作哨兵，可以用 `int` + `-1` 更清晰

## 编码约定

- C99，不用 GNU 扩展
- 不用 `//` 注释（兼容老编译器）
- 缩进 4 空格，不用 tab
- 函数名全小写下划线
- 结构体 typedef 用 `_t` 后缀
- 所有公开函数要在头文件里写 Doxygen 注释
- 新增文件要加进 `tests/run_tests.py` 的编译列表（如果是库文件）

## 修改后必须做的事

1. 跑 `python tests/run_tests.py`，必须全绿
2. 如果有 API 变更，同步更新 `README.md` 和 `docs/DESIGN.md`
3. 如果改了记录格式，在 `docs/DESIGN.md` 里写清楚，并考虑兼容性
4. 如果加了新的 `#define`，加到 README 的「配置」表

## 不要做的事

- **不要引入 libc 依赖**（`memcpy`、`printf` 等）——库的目标就是零依赖
- **不要用动态分配**
- **不要把 `fr_t` 变大** —— 它是静态分配的，嵌入式上很敏感
- **不要改记录格式而不做迁移** —— 已有设备的备份区会失效
- **不要在没有测试的情况下改 `fr_recover()`** —— 这是最关键的函数

## 问题排查

**测试报「write to non-erased byte」** —— `tflash_write` 检测到试图把 0 写成 1。通常是因为测试里忘记先擦除。

**`fr_protect_flash` 返回 `active = 0`** —— 依次检查：设备注册了吗？地址越界了吗？备份区够大吗？`fail_write` 没关？

**回滚没生效** —— 检查记录是否被 fr_unprotect 了。`fr_unprotect()` 之后就不会再回滚。

**编译报 `undefined reference to fr_crc16`** —— 忘记把 `src/fr_crc16.c` 加进构建。
