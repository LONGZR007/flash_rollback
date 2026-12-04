/**
 * @file    flash_rollback.h
 * @brief   掉电安全 Flash 数据备份库
 *
 * 用途
 * ----
 * 在修改 Flash 中一块关键数据前，先把「掉电时要恢复的内容」复制到备份区；
 * 修改完成后把备份标记为已完成。若中途掉电，下次上电时备份区里仍有一条
 * 「有效」记录，库会自动把内容写回，保证数据不会因为擦除中途掉电而损坏。
 *
 * 恢复内容有两种来源：
 *   - fr_protect_flash()：从目标 flash 读出原始数据（适合回滚）
 *   - fr_protect_data() ：由调用方提供新数据（适合重放写入）
 *
 * 使用流程
 * --------
 *   1. 填充 fr_t.bk（备份区设备）与 fr_t.log（可选）
 *   2. fr_register() 按设备索引注册被保护的目标设备
 *      （记录里保存该索引，与注册顺序无关）
 *   3. fr_init()    —— 上电时调用，自动回滚仍处于 PROTECT 的备份
 *   4. 修改数据前调用 fr_protect_flash()，成功后 fr_unprotect()
 *      推荐用 FR_PROTECT_FLASH() 宏，自动配对。
 *
 * 依赖
 * ----
 * 仅依赖 C99 标准库与 fr_crc16.h，不依赖任何芯片 / 项目头文件。
 *
 * 内存布局
 * --------
 * 记录头固定 32 字节，字段按 4 字节排布（见 fr_write_fn 的说明）。
 * 库按主机字节序无关的方式逐字节序列化，不依赖结构体对齐。
 * 若底层 flash 只能按字编程，调用方需要保证传入的 addr / len 为 4 的
 * 倍数；详见 fr_write_fn()。
 */

#ifndef FR_BACKUP_H
#define FR_BACKUP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================ 配置 ============================ */

/**
 * @brief 目标设备索引
 *
 * 每个被保护设备用一个固定的索引标识。记录头保存的是这个索引，
 * 而不是注册顺序，因此调整 fr_register() 的调用次序不会影响回滚。
 *
 * 枚举里预置了若干备用槽位，应用可按需为每一项赋予业务含义；
 * FR_MAX_TARGETS 取枚举最后一项，可用槽位数随之自动确定。
 * 已写入的记录依赖索引数值，给已有索引改名可以，但不要改动其数值。
 */
typedef enum
{
    FR_TARGET_0 = 0,
    FR_TARGET_1,
    FR_TARGET_2,
    FR_TARGET_3,
    FR_TARGET_4,
    FR_TARGET_5,
    FR_TARGET_6,
    FR_TARGET_7,

    FR_TARGET_COUNT   /**< 槽位总数，也是 FR_MAX_TARGETS 的值 */
} fr_target_t;

/** 最多可注册的目标 flash 设备数（由 fr_target_t 派生） */
#define FR_MAX_TARGETS  FR_TARGET_COUNT

/** 内部搬运缓冲区大小（堆栈/内存紧张时可调小） */
#ifndef FR_SCRATCH_SIZE
#define FR_SCRATCH_SIZE     256
#endif

/* ============================ 返回值 ============================ */

#define FR_OK               0       /**< 成功 */
#define FR_ERR_PARAM        (-1)    /**< 参数错误 */
#define FR_ERR_NO_DEV       (-2)    /**< 目标设备未注册 */
#define FR_ERR_NO_SPACE     (-3)    /**< 备份区空间不足 */
#define FR_ERR_IO           (-4)    /**< 底层读写失败 */

/* ============================ 日志 ============================ */

#define FR_LOG_ERROR        0
#define FR_LOG_WARN         1
#define FR_LOG_INFO         2
#define FR_LOG_DEBUG        3

/**
 * @brief 日志回调，可为 NULL
 *
 * @param user  注册时通过 fr_t.log_user 传入的上下文，原样透传
 * @param level FR_LOG_ERROR / FR_LOG_WARN / FR_LOG_INFO / FR_LOG_DEBUG
 * @param fmt   printf 风格格式串
 *
 * user 用于区分日志来自哪个实例。单实例场景可以忽略它。
 *
 * 注意：库本身不调用 printf，回调实现里是否用 vsnprintf 由调用方决定。
 * 回调在库的临界区内被调用，不要在里面调用本库的 API。
 */
typedef void (*fr_log_fn)(void *user, int level, const char *fmt, ...);

/* ============================ Flash 设备 ============================ */

/**
 * @brief 擦除一个扇区
 * @param ctx  用户上下文
 * @param addr 绝对地址（设备基址 + 偏移）
 * @return 0 成功，非 0 失败
 */
typedef int (*fr_erase_fn)(void *ctx, uint32_t addr);

/**
 * @brief 写入数据（不做擦除，由调用方保证已擦除）
 *
 * 库内部把记录头和记录按 4 字节排布：
 *   - 记录头固定 32 字节，字段都是 4 字节或 2 字节
 *   - 记录总长 = 32 + data_len + 4
 *
 * 库发起的写操作全部是 4 字节对齐的 4 字节写：
 *   - 头部、数据、数据 CRC 都按 4 字节边界排布
 *   - 解除保护时写 unprotect 字也是 4 字节对齐写
 *
 * 唯一需要调用方注意的例外：使用 fr_protect_exact() 时，
 * addr 和 len 由调用方给出，库不会补齐。若 len 不是 4 的倍数，
 * 后续记录会落在非 4 字节对齐的地址上。
 *
 * 如果底层 flash 只能按字编程、或要求地址/长度对齐，请保证
 * addr、len 为 4 的倍数。
 *
 * @return 0 成功，非 0 失败
 */
typedef int (*fr_write_fn)(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len);

/**
 * @brief 读取数据
 * @return 0 成功，非 0 失败
 */
typedef int (*fr_read_fn)(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len);

/**
 * @brief Flash 设备描述
 *
 * addr 为设备基址。库内部一律以「设备基址 + 偏移」的形式回调，
 * 因此调用方传入的地址可以是绝对地址（此时 addr 填 0），
 * 也可以是相对设备基址的偏移。
 */
typedef struct
{
    uint32_t    addr;         /**< 设备基址 */
    uint32_t    size;         /**< 设备大小（字节） */
    uint32_t    section_size; /**< 擦除扇区大小（字节），必须 > 0 */
    fr_erase_fn erase;        /**< 擦除回调 */
    fr_write_fn write;        /**< 写回调 */
    fr_read_fn  read;         /**< 读回调 */
    void        *ctx;         /**< 用户上下文，透传给回调 */
} fr_dev_t;

/* ============================ 备份实例 ============================ */

typedef struct
{
    fr_dev_t  bk;                           /**< 备份区设备 */
    fr_dev_t  *targets[FR_MAX_TARGETS];     /**< 被保护设备表，下标即设备索引 */
    fr_log_fn log;                          /**< 可为 NULL */
    void      *log_user;                    /**< 透传给 log 的上下文 */
    uint8_t   scratch[FR_SCRATCH_SIZE];     /**< 内部搬运缓冲 */
} fr_t;

/** 备份守卫：fr_protect_flash 成功时 active 为 1 */
typedef struct
{
    int      active;
    int      rec_off;   /**< 备份记录在备份区内的偏移 */
} fr_guard_t;

/* ============================ API ============================ */

/**
 * @brief 把一个被保护设备注册到指定索引
 *
 * 设备由 @p id（fr_target_t 枚举值）标识，库把它存入 bk->targets[id]。
 * 记录头保存的正是这个索引，与 register 的调用次序无关：只要索引不变，
 * 调整注册顺序或新增设备都不会让旧记录回滚到错误的设备。
 *
 * 同一索引重复注册同一个设备返回 FR_OK；注册不同设备会覆盖旧映射，
 * 请只在确认旧记录已无需回滚时这样做。
 *
 * @param id 设备索引，取自 fr_target_t；越界返回 FR_ERR_PARAM
 *
 * @return FR_OK 成功；FR_ERR_PARAM 参数或索引非法
 */
int fr_register(fr_t *bk, fr_target_t id, fr_dev_t *dev);

/**
 * @brief 初始化备份区并回滚所有未完成的备份
 *
 * 应在每次上电、使用任何数据之前调用一次。
 *
 * @return FR_OK 或负错误码
 */
int fr_init(fr_t *bk);

/**
 * @brief 擦除整个备份区（丢弃所有历史记录）
 */
int fr_format(fr_t *bk);

/**
 * @brief 备份目标 flash 中 [addr, addr+len) 所覆盖的完整扇区
 *
 * 备份内容直接从目标 flash 读出，是写入前的原始数据，掉电后用于回滚。
 * 会向前后扩展到扇区边界，回滚时整扇区擦写，不会破坏扇区内其他字节。
 * 返回的守卫在 fr_unprotect() 之前一直有效。
 */
fr_guard_t fr_protect_flash(fr_t *bk, fr_target_t id,
                            uint32_t addr, uint32_t len);

/**
 * @brief 备份目标 flash 中 [addr, addr+len) 所覆盖的完整扇区，
 *        [addr, addr+len) 的内容由调用方通过 data 提供，
 *        不必再从 flash 读回。
 *
 * 适用于数据原本就缓存在 RAM 中、或 flash 读取较慢的场景。
 *
 * data 是**掉电恢复时写回的内容**，通常是即将写入的整份新数据：
 * 掉电后上电会把它重新写回，等于重放这次写入。
 * 库会把它与前后扇区补齐部分拼成完整扇区记录。
 *
 * 回滚时整扇区写回，扇区内其他字节不受影响。
 */
fr_guard_t fr_protect_data(fr_t *bk, fr_target_t id,
                           uint32_t addr, uint32_t len, const uint8_t *data);

/**
 * @brief 原样备份：只备份 [addr, addr+len)，不扩展到扇区边界
 *
 * data 同样是**掉电恢复时写回的内容**，通常是即将写入的整份结构体；
 * 上电后若发现记录仍为 PROTECT，就把这份结构体重新写回去。
 *
 * 回滚时会擦除覆盖 [addr, addr+len) 的所有扇区，然后**只写回这 len 字节**，
 * 扇区内其余字节变为 0xFF。
 *
 * 这适用于「一个扇区里只放一个结构体、每次都整体重写」的场景：
 * 记录体积最小，且不依赖 flash 中扇区内的其他内容。
 *
 * 注意：如果扇区内还有其他需要保留的数据，请改用
 * fr_protect_data()，否则那些数据会在回滚后丢失。
 */
fr_guard_t fr_protect_exact(fr_t *bk, fr_target_t id,
                            uint32_t addr, uint32_t len,
                            const uint8_t *data);

/**
 * @brief 解除保护：把记录标记为 UNPROTECT，不再回滚
 *
 * 若在 fr_protect_flash 与 fr_unprotect 之间掉电，下次 fr_init() 会自动回滚。
 *
 * **放弃本次保护也用它。** fr_protect_flash 之后如果决定不写了（例如前置检查失败），
 * 直接调用 fr_unprotect 即可：记录被标记为 UNPROTECT，下次上电不会回滚，
 * 目标 flash 保持原样。反过来，如果不调用 fr_unprotect 就直接返回，
 * 记录会保持 PROTECT，下次上电会把数据重放回去——那不是放弃。
 *
 * @return FR_OK 成功；FR_ERR_IO 表示标记失败。
 *         标记失败时记录仍是 PROTECT，下次 fr_init() 会回滚本次写入，
 *         调用方应把本次数据视为「未保存成功」。
 */
int fr_unprotect(fr_t *bk, fr_guard_t *g);

/* ============================ 便捷宏 ============================ */

/**
 * @defgroup fr_macros 便捷宏
 *
 * 三个宏分别对应三个 fr_protect_*()，自动配对 protect / unprotect，
 * 适用于「临界区一定执行完」的简单场景：
 *
 *     FR_PROTECT_FLASH(&g_fb, FR_TARGET_0, addr, len)
 *     {
 *         my_flash_erase(addr);
 *         my_flash_write(addr, buf, len);
 *     }
 *
 * 通用注意事项（三个宏都适用）
 * ---------------------------
 * 1. **展开为 for 循环**，循环体只执行一次。
 *    - 不要写 `break`：会跳过 fr_unprotect，记录保持 PROTECT，下次上电回滚本次写入。
 *    - 不要写 `continue`：它只是跳到循环的增量表达式（即 fr_unprotect），
 *      结果和正常结束相同，但容易误读。
 * 2. **fr_protect_flash 失败时循环体不执行**。`active == 0` 时整个临界区被跳过，
 *    调用方无法从宏本身得知这次是否真的写了。需要区分「写了」和
 *    「没写」时，请手动调用 fr_protect_flash / fr_unprotect 并检查 `g.active`。
 * 3. **fr_unprotect 的返回值被丢弃**。fr_unprotect 失败时记录仍是 PROTECT，下次上电
 *    会回滚本次写入，而宏不会告诉你。需要感知解除保护失败时，请手动调用
 *    fr_protect_*() / fr_unprotect() 并检查返回值。
 * 4. 宏内定义的 `_fr_g` 是局部变量，临界区内不要再次声明同名变量，
 *    也不要嵌套使用同一个宏（内层会遮蔽外层）。
 *
 * @{
 */

/**
 * @brief 备份 [addr, addr+len) 覆盖的完整扇区（从 flash 读取原始数据），
 *        临界区结束后自动解除保护。
 *
 * 掉电后回滚到写入前的状态。等价于：
 *     fr_guard_t g = fr_protect_flash(bk, id, addr, len);
 *     if (g.active) { ...; fr_unprotect(bk, &g); }
 *
 * @param bk   备份实例
 * @param id   设备索引（fr_target_t）
 * @param addr 目标地址（相对设备基址）
 * @param len  字节数
 *
 * @see fr_protect_flash()
 */
#define FR_PROTECT_FLASH(bk, id, addr, len) \
    for (fr_guard_t _fr_g = fr_protect_flash((bk), (id), (addr), (len)); \
         _fr_g.active; (void)fr_unprotect((bk), &_fr_g))

/**
 * @brief 用调用方提供的 data 备份 [addr, addr+len) 覆盖的完整扇区，
 *        临界区结束后自动解除保护。
 *
 * data 是掉电恢复时写回的内容，通常是即将写入的新数据；掉电后上电
 * 会重放这次写入。等价于：
 *     fr_guard_t g = fr_protect_data(bk, id, addr, len, data);
 *     if (g.active) { ...; fr_unprotect(bk, &g); }
 *
 * @param bk   备份实例
 * @param id   设备索引（fr_target_t）
 * @param addr 目标地址（相对设备基址）
 * @param len  字节数
 * @param data 掉电恢复时写回的内容，不能为 NULL
 *
 * @see fr_protect_data()
 */
#define FR_PROTECT_DATA(bk, id, addr, len, data) \
    for (fr_guard_t _fr_g = fr_protect_data((bk), (id), (addr), (len), (data)); \
         _fr_g.active; (void)fr_unprotect((bk), &_fr_g))

/**
 * @brief 原样备份 [addr, addr+len)（不扩展到扇区边界），
 *        临界区结束后自动解除保护。
 *
 * 回滚时擦除覆盖的扇区后只写回这 len 字节，扇区其余部分变为 0xFF。
 * 适用于「一个扇区只放一个结构体、每次整体重写」的场景。
 * 等价于：
 *     fr_guard_t g = fr_protect_exact(bk, id, addr, len, data);
 *     if (g.active) { ...; fr_unprotect(bk, &g); }
 *
 * @param bk   备份实例
 * @param id   设备索引（fr_target_t）
 * @param addr 目标地址（相对设备基址）
 * @param len  字节数
 * @param data 掉电恢复时写回的内容，不能为 NULL
 *
 * @see fr_protect_exact()
 */
#define FR_PROTECT_EXACT(bk, id, addr, len, data) \
    for (fr_guard_t _fr_g = fr_protect_exact((bk), (id), (addr), (len), (data)); \
         _fr_g.active; (void)fr_unprotect((bk), &_fr_g))

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* FR_BACKUP_H */
