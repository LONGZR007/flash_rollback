
#include <stdio.h>
#include <string.h>

#include "flash_rollback.h"
#include "test_util.h"

/* 交叉编译冒烟测试：不跑逻辑，只验证库能在目标平台编译链接通过。
 * 由 run_tests.py 用于 ARM Cortex-M 等目标的编译验证。 */

#define SEC 4096u

int main(void)
{
    static tflash_t bk;
    static tflash_t dev;
    fr_t fb;
    fr_dev_t devd;

    tflash_init(&bk, 8 * 1024, SEC);
    tflash_init(&dev, 8 * 1024, SEC);

    memset(&fb, 0, sizeof(fb));
    fb.bk.addr = 0;
    fb.bk.size = bk.size;
    fb.bk.section_size = SEC;
    fb.bk.erase = tflash_erase;
    fb.bk.write = tflash_write;
    fb.bk.read = tflash_read;
    fb.bk.ctx = &bk;

    devd.addr = 0;
    devd.size = dev.size;
    devd.section_size = SEC;
    devd.erase = tflash_erase;
    devd.write = tflash_write;
    devd.read = tflash_read;
    devd.ctx = &dev;

    fr_register(&fb, FR_TARGET_0, &devd);
    fr_init(&fb);
    return 0;
}
