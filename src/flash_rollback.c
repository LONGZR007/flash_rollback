/**
 * @file    flash_rollback.c
 * @brief   掉电安全 Flash 数据备份库实现
 *
 * 备份区记录格式（小端）：
 *
 *  偏移  长度  字段
 *  0     4     head        标识 0x5A17C3E9
 *  4     4     protect      fr_protect_flash 时写入 0xA3D96B1F，此后不再改变
 *  8     4     len         整条记录长度（含头部与尾部 CRC）
 *  12    4     type        目标设备索引（fr_target_t，见头文件）
 *  16    4     start_addr  被保护区域的起始地址
 *  20    4     mode        0 = 扇区对齐备份；1 = 原样备份
 *  24    2     crc         头部前 24 字节的 CRC（head/protect/len/type/start/mode）
 *  26    2     reserved    保留，0xFFFF
 *  28    4     unprotect    fr_unprotect 时写入 0x6C2E84D7，擦除态为 0xFFFFFFFF
 *  32    ...   data        被备份的数据
 *  len-4 4     crc         数据的 CRC
 *
 * 掉电时序：
 *   protect   —— 写头部(protect=0xA3D96B1F) + 写数据 + 写数据 CRC
 *   unprotect —— 写 unprotect=0x6C2E84D7
 * 若在 fr_protect_flash 与 fr_unprotect 之间掉电，unprotect 仍是擦除态，上电时自动回滚。
 *
 * 状态判定：
 *   unprotect == 0x6C2E84D7                      → UNPROTECT（已解除保护）
 *   protect == 0xA3D96B1F 且 unprotect == 0xFFFF… → PROTECT（受保护，回滚）
 *   全 0xFF                                      → IDLE
 *   其它                                         → DAMAGE
 *
 * protect 与 unprotect 是两个独立的 4 字节字，fr_unprotect 只写一个全新的字，
 * 不做读-改-写，也不重算头部 CRC。头部 CRC 只覆盖永不变更的静态字段，
 * 因此只需要一个 CRC。
 *
 * 两种模式：
 *   mode == 0（对齐）：备份区间扩展到扇区边界，回滚时整扇区写回，
 *                     扇区内未被备份的字节保持原样。
 *   mode == 1（原样）：只备份 [addr, addr+len) 本身，回滚时擦除覆盖的
 *                     扇区后只写回这 len 字节，扇区内其余字节变为 0xFF。
 *                     适用于「一个扇区只放一个结构体、每次整结构体重写」
 *                     的场景。
 *
 * 对齐约定：
 *   头部固定 32 字节，所有字段都是 4 字节或 2 字节，头部内无填充。
 *   记录总长 = 32 + data_len + 4。对齐模式下 data_len 已补齐到
 *   section_size 的整数倍，因此记录总长是 4 的倍数，下一条记录也
 *   从 4 字节对齐的地址开始。
 *
 *   原样模式下 data_len 由调用方给出，若 len 不是 4 的倍数，后续
 *   记录会落在非 4 字节对齐的地址上。库内部用 uint8_t 缓冲区逐字节
 *   序列化，自身不受影响；但底层 flash 若要求按字编程，调用方需要
 *   自行保证 len 为 4 的倍数。
 */

#include "flash_rollback.h"
#include "fr_crc16.h"

/* ============================ 记录布局 ============================ */

#define FR_REC_HEAD         0x5A17C3E9u

#define FR_FLAG_IDLE      0xFFFFFFFFu
#define FR_FLAG_PROTECT   0xA3D96B1Fu
#define FR_FLAG_UNPROTECT 0x6C2E84D7u
#define FR_FLAG_DAMAGE    0xD41B7F02u

#define FR_REC_OFF_HEAD      0u
#define FR_REC_OFF_PROTECT   4u
#define FR_REC_OFF_LEN       8u
#define FR_REC_OFF_TYPE      12u
#define FR_REC_OFF_START     16u
#define FR_REC_OFF_MODE      20u
#define FR_REC_OFF_CRC       24u
#define FR_REC_OFF_RSVD      26u
#define FR_REC_OFF_UNPROTECT 28u
#define FR_REC_HEAD_LEN      32u     /**< 头部总长 */
#define FR_REC_CRC_LEN       4u      /**< 尾部 CRC 长度 */
#define FR_REC_MIN_LEN       (FR_REC_HEAD_LEN + FR_REC_CRC_LEN)

/** 参与头部 CRC 的字节数（head/protect/len/type/start/mode） */
#define FR_REC_CRC_COVER    24u

/** 记录模式 */
#define FR_MODE_ALIGNED     0u      /**< 备份区间扩展到扇区边界 */
#define FR_MODE_EXACT       1u      /**< 只备份 [addr, addr+len) */

/* ============================ 内部工具 ============================ */

#define FR_LOG(bk, lvl, ...)                                        \
    do                                                              \
    {                                                               \
        if ((bk) != NULL && (bk)->log != NULL)                      \
        {                                                           \
            (bk)->log((bk)->log_user, (lvl), __VA_ARGS__);          \
        }                                                           \
    } while (0)

static uint32_t fr_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t fr_get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void fr_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void fr_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* 设备回调封装，统一以「基址 + 偏移」访问 */

static int fr_erase(fr_dev_t *dev, uint32_t off)
{
    if (dev->erase == NULL)
    {
        return FR_ERR_IO;
    }
    return dev->erase(dev->ctx, dev->addr + off) == 0 ? FR_OK : FR_ERR_IO;
}

static int fr_write(fr_dev_t *dev, uint32_t off, const uint8_t *buf, uint32_t len)
{
    if (dev->write == NULL)
    {
        return FR_ERR_IO;
    }
    return dev->write(dev->ctx, dev->addr + off, buf, len) == 0 ? FR_OK : FR_ERR_IO;
}

static int fr_read(fr_dev_t *dev, uint32_t off, uint8_t *buf, uint32_t len)
{
    if (dev->read == NULL)
    {
        return FR_ERR_IO;
    }
    return dev->read(dev->ctx, dev->addr + off, buf, len) == 0 ? FR_OK : FR_ERR_IO;
}

/** 备份区设备校验 */
static int fr_bk_ready(const fr_t *bk)
{
    return (bk != NULL) &&
           (bk->bk.section_size > 0) &&
           (bk->bk.size > 0) &&
           (bk->bk.erase != NULL) &&
           (bk->bk.write != NULL) &&
           (bk->bk.read != NULL);
}

/* ============================ 记录状态 ============================ */

/**
 * @brief 解析头部，返回状态
 * @param hdr 读出的 FR_REC_HEAD_LEN 字节头部
 *
 * 判定顺序很重要：
 *   1. unprotect 已写入 → UNPROTECT（无论 protect 如何，fr_unprotect 优先）
 *   2. head 合法 + CRC 正确 + protect 已写入 → PROTECT
 *   3. 全 0xFF → IDLE
 *   4. 其它 → DAMAGE
 */
static uint32_t fr_rec_state(const uint8_t *hdr)
{
    uint32_t head      = fr_get_le32(hdr + FR_REC_OFF_HEAD);
    uint32_t protect   = fr_get_le32(hdr + FR_REC_OFF_PROTECT);
    uint32_t unprotect = fr_get_le32(hdr + FR_REC_OFF_UNPROTECT);
    uint32_t start     = fr_get_le32(hdr + FR_REC_OFF_START);
    uint32_t len       = fr_get_le32(hdr + FR_REC_OFF_LEN);
    uint16_t crc       = fr_get_le16(hdr + FR_REC_OFF_CRC);

    /* fr_unprotect 已经写过 unprotect，记录不再需要回滚。
     * 先判 unprotect：即使 protect 字段损坏，只要 fr_unprotect 写完了就是已解除保护。 */
    if (unprotect == FR_FLAG_UNPROTECT)
    {
        return FR_FLAG_UNPROTECT;
    }

    if (head == FR_REC_HEAD)
    {
        if (protect == FR_FLAG_PROTECT &&
            fr_crc16(FR_CRC16_INIT, hdr, FR_REC_CRC_COVER) == crc)
        {
            return FR_FLAG_PROTECT;
        }
        return FR_FLAG_DAMAGE;
    }

    /* 全 0xFF 视为空闲 */
    if (head == FR_FLAG_IDLE && protect == FR_FLAG_IDLE &&
        start == FR_FLAG_IDLE && len == FR_FLAG_IDLE &&
        fr_get_le32(hdr + FR_REC_OFF_MODE) == FR_FLAG_IDLE &&
        unprotect == FR_FLAG_IDLE)
    {
        return FR_FLAG_IDLE;
    }

    return FR_FLAG_DAMAGE;
}

/** 擦除整个备份区 */
int fr_format(fr_t *bk)
{
    uint32_t off;

    if (!fr_bk_ready(bk))
    {
        return FR_ERR_PARAM;
    }

    for (off = 0; off < bk->bk.size; off += bk->bk.section_size)
    {
        if (fr_erase(&bk->bk, off) != FR_OK)
        {
            return FR_ERR_IO;
        }
    }

    FR_LOG(bk, FR_LOG_INFO, "backup area formatted\r\n");
    return FR_OK;
}

/**
 * @brief 在备份区找到一条空闲记录的位置
 * @param need 需要的连续字节数
 * @param off  输出偏移
 *
 * 记录是顺序追加的，正常情况下只会遇到 IDLE / PROTECT / UNPROTECT 三种状态。
 * 一旦遇到 DAMAGE，说明「已写入区域全是 0xFF」这个不变量被破坏，
 * 此时继续按 24 字节步进可能在损坏记录的 payload 中间重新同步，
 * 把新记录写进未擦除的区域。因此直接整体格式化。
 */
static int fr_find_idle(fr_t *bk, uint32_t need, uint32_t *off)
{
    uint8_t hdr[FR_REC_HEAD_LEN];
    uint32_t addr = 0;
    uint32_t size = 0;
    uint32_t flag;

    if (bk->bk.size < need)
    {
        FR_LOG(bk, FR_LOG_ERROR, "backup area too small (%u < %u)\r\n", bk->bk.size, need);
        return FR_ERR_NO_SPACE;
    }

    while ((size + FR_REC_HEAD_LEN) < bk->bk.size)
    {
        if (fr_read(&bk->bk, addr, hdr, FR_REC_HEAD_LEN) != FR_OK)
        {
            return FR_ERR_IO;
        }

        flag = fr_rec_state(hdr);
        if (flag == FR_FLAG_IDLE)
        {
            if (bk->bk.size - size >= need)
            {
                *off = addr;
            }
            else
            {
                /* 尾部剩余空间不够，整体格式化后从头使用 */
                fr_format(bk);
                *off = 0;
            }
            return FR_OK;
        }

        if (flag == FR_FLAG_DAMAGE)
        {
            FR_LOG(bk, FR_LOG_WARN, "damaged record at 0x%08X, format\r\n", (unsigned)addr);
            if (fr_format(bk) != FR_OK)
            {
                return FR_ERR_IO;
            }
            *off = 0;
            return FR_OK;
        }

        {
            uint32_t len = fr_get_le32(hdr + FR_REC_OFF_LEN);

            if (len < FR_REC_MIN_LEN || len > bk->bk.size - size)
            {
                /* 长度字段损坏，按损坏记录跳过 */
                addr += FR_REC_HEAD_LEN;
                size += FR_REC_HEAD_LEN;
            }
            else
            {
                addr += len;
                size += len;
            }
        }
    }

    /* 备份区已满，整体格式化后从头使用 */
    fr_format(bk);
    *off = 0;
    return FR_OK;
}

/* ============================ 头部读写 ============================ */

/**
 * @brief 构造头部
 * @param already_unprotected 非 0 时同时把 unprotect 置为已解除保护
 *
 * PROTECT 状态下 unprotect 保持擦除态 0xFFFFFFFF，fr_unprotect 之后只需单独写这一个字。
 */
static void fr_build_header(uint8_t *hdr, uint32_t len, uint32_t type,
                            uint32_t start, uint32_t mode, int already_unprotected)
{
    fr_put_le32(hdr + FR_REC_OFF_HEAD, FR_REC_HEAD);
    fr_put_le32(hdr + FR_REC_OFF_PROTECT, FR_FLAG_PROTECT);
    fr_put_le32(hdr + FR_REC_OFF_LEN, len);
    fr_put_le32(hdr + FR_REC_OFF_TYPE, type);
    fr_put_le32(hdr + FR_REC_OFF_START, start);
    fr_put_le32(hdr + FR_REC_OFF_MODE, mode);
    fr_put_le16(hdr + FR_REC_OFF_RSVD, 0xFFFFu);
    fr_put_le32(hdr + FR_REC_OFF_UNPROTECT,
                already_unprotected ? FR_FLAG_UNPROTECT : 0xFFFFFFFFu);
}

/** 写入头部（PROTECT 状态，unprotect 保持擦除态） */
static int fr_write_header(fr_t *bk, uint32_t off, uint32_t type,
                           uint32_t start, uint32_t data_len, uint32_t mode)
{
    uint8_t hdr[FR_REC_HEAD_LEN];
    uint32_t total = FR_REC_HEAD_LEN + data_len + FR_REC_CRC_LEN;
    uint16_t crc;

    fr_build_header(hdr, total, type, start, mode, 0);
    crc = fr_crc16(FR_CRC16_INIT, hdr, FR_REC_CRC_COVER);
    fr_put_le16(hdr + FR_REC_OFF_CRC, crc);

    return fr_write(&bk->bk, off, hdr, FR_REC_HEAD_LEN);
}

/**
 * @brief 把记录标记为已解除保护
 *
 * 只写 unprotect 一个 4 字节字（从 0xFFFFFFFF 清成 0x6C2E84D7），
 * 不读-改-写，也不重算头部 CRC。中途掉电时该字仍是擦除态，
 * 记录保持 PROTECT，下次上电多回滚一次（安全方向）。
 */
static int fr_mark_unprotect(fr_t *bk, uint32_t off)
{
    uint8_t word[4];

    fr_put_le32(word, FR_FLAG_UNPROTECT);
    return fr_write(&bk->bk, off + FR_REC_OFF_UNPROTECT, word, 4);
}

/* ============================ 数据区 ============================ */

/**
 * @brief 把目标设备 [start, start+data_len) 分块搬运到备份区
 * @param buf 非 NULL 时作为数据源，否则从目标设备读取
 */
static int fr_copy_out(fr_t *bk, fr_dev_t *dev, uint32_t start,
                       uint32_t data_len, uint32_t rec_off, const uint8_t *buf)
{
    uint32_t done = 0;
    uint16_t crc = FR_CRC16_INIT;
    uint8_t crc_buf[FR_REC_CRC_LEN];

    while (done < data_len)
    {
        uint32_t n = data_len - done;
        const uint8_t *src;

        if (n > FR_SCRATCH_SIZE)
        {
            n = FR_SCRATCH_SIZE;
        }

        if (buf != NULL)
        {
            src = buf + done;
        }
        else
        {
            if (fr_read(dev, start + done, bk->scratch, n) != FR_OK)
            {
                return FR_ERR_IO;
            }
            src = bk->scratch;
        }

        crc = fr_crc16(crc, src, n);
        if (fr_write(&bk->bk, rec_off + FR_REC_HEAD_LEN + done, src, n) != FR_OK)
        {
            return FR_ERR_IO;
        }
        done += n;
    }

    fr_put_le32(crc_buf, crc);
    return fr_write(&bk->bk, rec_off + FR_REC_HEAD_LEN + data_len,
                    crc_buf, FR_REC_CRC_LEN);
}

/** 计算备份区内数据区的 CRC */
static int fr_calc_crc(fr_t *bk, uint32_t data_len, uint32_t rec_off,
                       uint16_t *out)
{
    uint32_t done = 0;
    uint16_t crc = FR_CRC16_INIT;

    while (done < data_len)
    {
        uint32_t n = data_len - done;

        if (n > FR_SCRATCH_SIZE)
        {
            n = FR_SCRATCH_SIZE;
        }
        if (fr_read(&bk->bk, rec_off + FR_REC_HEAD_LEN + done, bk->scratch, n) != FR_OK)
        {
            return FR_ERR_IO;
        }
        crc = fr_crc16(crc, bk->scratch, n);
        done += n;
    }

    *out = crc;
    return FR_OK;
}

/** 校验备份区记录的数据 CRC */
static int fr_verify_crc(fr_t *bk, uint32_t data_len, uint32_t rec_off)
{
    uint8_t crc_buf[FR_REC_CRC_LEN];
    uint16_t crc_calc;

    if (fr_calc_crc(bk, data_len, rec_off, &crc_calc) != FR_OK)
    {
        return FR_ERR_IO;
    }
    if (fr_read(&bk->bk, rec_off + FR_REC_HEAD_LEN + data_len,
                crc_buf, FR_REC_CRC_LEN) != FR_OK)
    {
        return FR_ERR_IO;
    }

    return (fr_get_le32(crc_buf) == (uint32_t)crc_calc) ? FR_OK : FR_ERR_IO;
}

/* ============================ 恢复 ============================ */

/** 恢复一条 PROTECT 记录，然后把它标记为 UNPROTECT */
static int fr_recover(fr_t *bk, uint32_t rec_off)
{
    uint8_t hdr[FR_REC_HEAD_LEN];
    uint32_t flag;
    uint32_t len;
    uint32_t type;
    uint32_t start;
    uint32_t mode;
    uint32_t data_len;
    uint32_t done;
    fr_dev_t *dev;

    if (fr_read(&bk->bk, rec_off, hdr, FR_REC_HEAD_LEN) != FR_OK)
    {
        return FR_ERR_IO;
    }

    flag  = fr_get_le32(hdr + FR_REC_OFF_PROTECT);
    len   = fr_get_le32(hdr + FR_REC_OFF_LEN);
    type  = fr_get_le32(hdr + FR_REC_OFF_TYPE);
    start = fr_get_le32(hdr + FR_REC_OFF_START);
    mode  = fr_get_le32(hdr + FR_REC_OFF_MODE);

    if (flag != FR_FLAG_PROTECT || len < FR_REC_MIN_LEN || len > bk->bk.size ||
        (mode != FR_MODE_ALIGNED && mode != FR_MODE_EXACT))
    {
        return FR_ERR_PARAM;
    }

    data_len = len - FR_REC_HEAD_LEN - FR_REC_CRC_LEN;

    /* 校验数据完整性，损坏则直接丢弃 */
    if (fr_verify_crc(bk, data_len, rec_off) != FR_OK)
    {
        FR_LOG(bk, FR_LOG_ERROR, "backup crc mismatch, drop\r\n");
        fr_mark_unprotect(bk, rec_off);
        return FR_OK;   /* 记录已丢弃，不是 IO 错误 */
    }

    if (type >= (uint32_t)FR_MAX_TARGETS || bk->targets[type] == NULL)
    {
        FR_LOG(bk, FR_LOG_ERROR, "backup target %u not registered\r\n", type);
        fr_mark_unprotect(bk, rec_off);
        return FR_OK;   /* 记录已丢弃，不是 IO 错误 */
    }
    dev = bk->targets[type];

    /* 越界检查：记录内容不可信，避免擦写目标设备之外的区域。
     * EXACT 模式只写回 [start, start+data_len)，但擦除会扩展到扇区边界，
     * 因此擦除范围也要检查。 */
    if (dev->size != 0 && (start > dev->size || data_len > dev->size - start))
    {
        FR_LOG(bk, FR_LOG_ERROR, "backup range 0x%08X+%u out of device\r\n",
               (unsigned)start, (unsigned)data_len);
        fr_mark_unprotect(bk, rec_off);
        return FR_OK;   /* 记录已丢弃，不是 IO 错误 */
    }

    /* 擦除覆盖 data_len 的所有扇区 */
    if (mode == FR_MODE_EXACT && dev->section_size != 0)
    {
        uint32_t first = start - (start % dev->section_size);

        if (dev->size != 0 &&
            (first > dev->size ||
             ((data_len + (start % dev->section_size)) > dev->size - first)))
        {
            FR_LOG(bk, FR_LOG_ERROR, "erase range 0x%08X out of device\r\n",
                   (unsigned)first);
            fr_mark_unprotect(bk, rec_off);
            return FR_OK;
        }
        for (done = first; done < start + data_len; done += dev->section_size)
        {
            if (fr_erase(dev, done) != FR_OK)
            {
                return FR_ERR_IO;
            }
        }
    }
    else
    {
        for (done = 0; done < data_len; done += dev->section_size)
        {
            if (fr_erase(dev, start + done) != FR_OK)
            {
                return FR_ERR_IO;
            }
        }
    }

    /* 写回数据 */
    done = 0;
    while (done < data_len)
    {
        uint32_t n = data_len - done;

        if (n > FR_SCRATCH_SIZE)
        {
            n = FR_SCRATCH_SIZE;
        }
        if (fr_read(&bk->bk, rec_off + FR_REC_HEAD_LEN + done,
                    bk->scratch, n) != FR_OK)
        {
            return FR_ERR_IO;
        }
        if (fr_write(dev, start + done, bk->scratch, n) != FR_OK)
        {
            return FR_ERR_IO;
        }
        done += n;
    }

    FR_LOG(bk, FR_LOG_INFO, "restored backup at 0x%08X (%u bytes)\r\n",
           (unsigned)start, (unsigned)data_len);

    fr_mark_unprotect(bk, rec_off);
    return FR_OK;
}

/* ============================ 公开 API ============================ */

int fr_register(fr_t *bk, fr_target_t id, fr_dev_t *dev)
{
    if (bk == NULL || dev == NULL || dev->section_size == 0 ||
        (uint32_t)id >= (uint32_t)FR_MAX_TARGETS)
    {
        return FR_ERR_PARAM;
    }

    bk->targets[(uint32_t)id] = dev;
    return FR_OK;
}

int fr_init(fr_t *bk)
{
    uint8_t hdr[FR_REC_HEAD_LEN];
    uint32_t off = 0;
    uint32_t size = 0;
    int ret = FR_OK;
    int failed = 0;

    if (!fr_bk_ready(bk))
    {
        return FR_ERR_PARAM;
    }

    while ((size + FR_REC_HEAD_LEN) < bk->bk.size)
    {
        uint32_t flag;
        uint32_t len;

        if (fr_read(&bk->bk, off, hdr, FR_REC_HEAD_LEN) != FR_OK)
        {
            return FR_ERR_IO;
        }

        flag = fr_rec_state(hdr);
        len  = fr_get_le32(hdr + FR_REC_OFF_LEN);

        if (flag == FR_FLAG_IDLE)
        {
            break;
        }

        if (flag == FR_FLAG_PROTECT)
        {
            /* 单条回滚失败不能中断扫描，但要让调用方知道 */
            if (fr_recover(bk, off) != FR_OK)
            {
                failed = 1;
                ret = FR_ERR_IO;
            }
        }
        else if (flag == FR_FLAG_DAMAGE)
        {
            /* 正常掉电不会产生 DAMAGE，出现即说明备份区不可信：
             * 继续扫描可能在损坏记录的 payload 中间误同步，
             * 因此整体格式化。 */
            FR_LOG(bk, FR_LOG_WARN, "damaged record at 0x%08X, format\r\n", (unsigned)off);
            if (fr_format(bk) != FR_OK)
            {
                return FR_ERR_IO;
            }
            return failed ? ret : FR_OK;
        }

        if (len < FR_REC_MIN_LEN || len > bk->bk.size - size)
        {
            off += FR_REC_HEAD_LEN;
            size += FR_REC_HEAD_LEN;
        }
        else
        {
            off += len;
            size += len;
        }
    }

    if ((size + FR_REC_HEAD_LEN) >= bk->bk.size)
    {
        fr_format(bk);
    }

    return ret;
}

/**
 * @brief 三个 fr_protect_* 的公共实现
 * @param id       目标设备索引，直接写入记录头并用于回滚查表
 * @param mode     0: 源为 flash；1: 源为调用方提供的原始数据缓冲
 * @param buf      mode == 1 时 [addr, addr+len) 的内容（掉电时写回）
 * @param rec_mode FR_MODE_ALIGNED（扩展到扇区边界）或 FR_MODE_EXACT（原样）
 */
static fr_guard_t fr_protect_common(fr_t *bk, fr_target_t id,
                                    uint32_t addr, uint32_t len,
                                    const uint8_t *buf, int mode,
                                    uint32_t rec_mode)
{
    fr_guard_t g;
    fr_dev_t *dev;
    uint32_t type;
    uint32_t start;
    uint32_t data_len;
    uint32_t first_pad;
    uint32_t sec;
    uint32_t off;

    g.active = 0;
    g.rec_off = -1;

    if (!fr_bk_ready(bk) || (uint32_t)id >= (uint32_t)FR_MAX_TARGETS || len == 0)
    {
        return g;
    }
    if (mode == 1 && buf == NULL)
    {
        return g;
    }

    dev = bk->targets[(uint32_t)id];
    if (dev == NULL || dev->section_size == 0)
    {
        FR_LOG(bk, FR_LOG_ERROR, "target %u not registered\r\n", (unsigned)id);
        return g;
    }

    /* 记录头存设备索引，与注册次序无关 */
    type = (uint32_t)id;

    /* 越界检查（dev->size == 0 表示不做限制） */
    if (dev->size != 0 && (addr > dev->size || len > dev->size - addr))
    {
        FR_LOG(bk, FR_LOG_ERROR, "backup range out of device\r\n");
        return g;
    }

    sec = dev->section_size;
    if (rec_mode == FR_MODE_EXACT)
    {
        /* 原样备份：不扩展，也不补足扇区 */
        start = addr;
        first_pad = 0;
        data_len = len;
    }
    else
    {
        /* 向前对齐到扇区边界，并补足到扇区整数倍 */
        first_pad = addr % sec;
        start = addr - first_pad;
        data_len = len + first_pad;
        if (data_len % sec)
        {
            data_len += sec - (data_len % sec);
        }
    }

    if (fr_find_idle(bk, FR_REC_HEAD_LEN + data_len + FR_REC_CRC_LEN, &off) != FR_OK)
    {
        return g;
    }

    if (fr_write_header(bk, off, type, start, data_len, rec_mode) != FR_OK)
    {
        return g;
    }

    if (mode == 0)
    {
        /* 整段从目标设备读出 */
        if (fr_copy_out(bk, dev, start, data_len, off, NULL) != FR_OK)
        {
            return g;
        }
    }
    else if (rec_mode == FR_MODE_EXACT)
    {
        /* 原样备份：只写 buf，不做补齐 */
        if (fr_copy_out(bk, dev, start, data_len, off, buf) != FR_OK)
        {
            return g;
        }
    }
    else
    {
        /* 首部补齐区 + 缓冲 + 尾部补齐区，补齐部分从设备读出 */
        uint32_t done = 0;
        uint16_t crc = FR_CRC16_INIT;
        uint8_t crc_buf[FR_REC_CRC_LEN];

        while (done < first_pad)
        {
            uint32_t n = first_pad - done;

            if (n > FR_SCRATCH_SIZE)
            {
                n = FR_SCRATCH_SIZE;
            }
            if (fr_read(dev, start + done, bk->scratch, n) != FR_OK)
            {
                return g;
            }
            crc = fr_crc16(crc, bk->scratch, n);
            if (fr_write(&bk->bk, off + FR_REC_HEAD_LEN + done,
                         bk->scratch, n) != FR_OK)
            {
                return g;
            }
            done += n;
        }

        crc = fr_crc16(crc, buf, len);
        if (fr_write(&bk->bk, off + FR_REC_HEAD_LEN + done, buf, len) != FR_OK)
        {
            return g;
        }
        done += len;

        while (done < data_len)
        {
            uint32_t n = data_len - done;

            if (n > FR_SCRATCH_SIZE)
            {
                n = FR_SCRATCH_SIZE;
            }
            if (fr_read(dev, start + done, bk->scratch, n) != FR_OK)
            {
                return g;
            }
            crc = fr_crc16(crc, bk->scratch, n);
            if (fr_write(&bk->bk, off + FR_REC_HEAD_LEN + done,
                         bk->scratch, n) != FR_OK)
            {
                return g;
            }
            done += n;
        }

        fr_put_le32(crc_buf, crc);
        if (fr_write(&bk->bk, off + FR_REC_HEAD_LEN + data_len,
                     crc_buf, FR_REC_CRC_LEN) != FR_OK)
        {
            return g;
        }
    }

    g.active = 1;
    g.rec_off = (int)off;
    return g;
}

fr_guard_t fr_protect_flash(fr_t *bk, fr_target_t id,
                            uint32_t addr, uint32_t len)
{
    return fr_protect_common(bk, id, addr, len, NULL, 0, FR_MODE_ALIGNED);
}

fr_guard_t fr_protect_data(fr_t *bk, fr_target_t id,
                           uint32_t addr, uint32_t len, const uint8_t *data)
{
    return fr_protect_common(bk, id, addr, len, data, 1, FR_MODE_ALIGNED);
}

fr_guard_t fr_protect_exact(fr_t *bk, fr_target_t id,
                            uint32_t addr, uint32_t len,
                            const uint8_t *data)
{
    return fr_protect_common(bk, id, addr, len, data, 1, FR_MODE_EXACT);
}

int fr_unprotect(fr_t *bk, fr_guard_t *g)
{
    int rc = FR_OK;

    if (g == NULL)
    {
        return FR_ERR_PARAM;
    }

    if (bk != NULL && g->rec_off >= 0 && fr_bk_ready(bk))
    {
        rc = fr_mark_unprotect(bk, (uint32_t)g->rec_off);
        if (rc != FR_OK)
        {
            /* 标记失败：记录仍是 PROTECT，下次上电会回滚本次写入 */
            FR_LOG(bk, FR_LOG_ERROR, "fr_unprotect failed at 0x%08X\r\n",
                   (unsigned)g->rec_off);
        }
    }

    g->rec_off = -1;
    g->active = 0;
    return rc;
}
