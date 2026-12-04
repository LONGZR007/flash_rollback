
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "flash_rollback.h"
#include "test_util.h"

#define SEC   4096u
#define DEVSZ (32u * 1024u)

int main(int argc, char **argv)
{
    static tflash_t bk;
    static tflash_t dev;
    fr_t fb;
    fr_dev_t devd;
    uint8_t shadow[DEVSZ];
    int iters = (argc > 1) ? atoi(argv[1]) : 20000;
    int i;
    int fails = 0;

    srand(20241202);

    for (i = 0; i < iters; i++)
    {
        uint32_t addr, len;
        int do_unprotect;
        fr_guard_t g;
        uint32_t k;

        tflash_init(&bk, 32 * 1024, SEC);
        tflash_init(&dev, DEVSZ, SEC);

        memset(&fb, 0, sizeof(fb));
        fb.bk.addr = 0;
        fb.bk.size = bk.size;
        fb.bk.section_size = SEC;
        fb.bk.erase = tflash_erase;
        fb.bk.write = tflash_write;
        fb.bk.read = tflash_read;
        fb.bk.ctx = &bk;

        devd.addr = 0;
        devd.size = DEVSZ;
        devd.section_size = SEC;
        devd.erase = tflash_erase;
        devd.write = tflash_write;
        devd.read = tflash_read;
        devd.ctx = &dev;

        fr_register(&fb, FR_TARGET_0, &devd);

        for (k = 0; k < DEVSZ; k++)
        {
            dev.mem[k] = (uint8_t)(rand() & 0xFF);
        }
        memcpy(shadow, dev.mem, DEVSZ);

        addr = (uint32_t)(rand() % DEVSZ);
        len = (uint32_t)(rand() % 6000) + 1;
        if (addr + len > DEVSZ)
        {
            len = DEVSZ - addr;
        }
        do_unprotect = rand() & 1;

        g = fr_protect_flash(&fb, FR_TARGET_0, addr, len);

        if (do_unprotect)
        {
            if (g.active)
            {
                fr_unprotect(&fb, &g);
            }
            memset(&dev.mem[addr], (uint8_t)(rand() & 0xFF), len);
            memcpy(shadow, dev.mem, DEVSZ);

            if (fr_init(&fb) != FR_OK)
            {
                printf("iter %d: init failed\n", i);
                fails++;
            }
            if (memcmp(dev.mem, shadow, DEVSZ) != 0)
            {
                printf("iter %d: unprotected data rolled back\n", i);
                fails++;
            }
        }
        else if (g.active)
        {
            memset(&dev.mem[addr], 0x00, len);
            if (fr_init(&fb) != FR_OK)
            {
                printf("iter %d: init failed\n", i);
                fails++;
            }
            if (memcmp(dev.mem, shadow, DEVSZ) != 0)
            {
                printf("iter %d: rollback mismatch addr=%u len=%u\n", i, addr, len);
                fails++;
            }
        }

        if (fails > 5)
        {
            break;
        }
    }

    if (fails)
    {
        printf("STRESS FAILED: %d failures\n", fails);
        return 1;
    }

    printf("STRESS PASSED (%d iterations)\n", iters);
    return 0;
}
