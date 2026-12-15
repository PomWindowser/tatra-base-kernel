/*
 * drivertest.tat - Check the loaded tbdg.to header at its fixed address.
 *
 * Author: PomWindowser, 2026
 */
#include "tools_common.h"

#define DRIVER_BASE    0x00070000u
#define DRIVER_END     0x00080000u
#define EXPECTED_MAGIC 0x31565244u  /* "DRV1" */
#define EXPECTED_ABI   1u

/* struct to_driver layout (to_api.h): magic, abi, name, then callbacks. */
#define DRV_WORD_MAGIC 0
#define DRV_WORD_ABI   1
#define DRV_WORD_NAME  2
#define DRV_WORD_INIT  3
#define DRV_WORD_CLEAR 4
#define DRV_WORD_FILL  5
#define DRV_WORD_GLYPH 6
#define DRV_WORD_TICK  7
#define DRV_WORD_IRQ   8
#define DRV_WORD_UNLOAD 9

static void print_hex32(struct tat_api *api, unsigned int value)
{
    static const char digits[] = "0123456789abcdef";
    int shift;
    api->print("0x");
    for (shift = 28; shift >= 0; shift -= 4)
        api->putchar(digits[(value >> shift) & 0xFu]);
}

static int in_window(unsigned int ptr)
{
    return ptr >= DRIVER_BASE && ptr < DRIVER_END;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    volatile unsigned int *header = (volatile unsigned int *)DRIVER_BASE;
    unsigned int magic = header[DRV_WORD_MAGIC];
    unsigned int abi = header[DRV_WORD_ABI];
    unsigned int name = header[DRV_WORD_NAME];
    unsigned int init = header[DRV_WORD_INIT];
    unsigned int clear = header[DRV_WORD_CLEAR];
    unsigned int fill = header[DRV_WORD_FILL];
    unsigned int glyph = header[DRV_WORD_GLYPH];
    unsigned int tick = header[DRV_WORD_TICK];
    unsigned int irq = header[DRV_WORD_IRQ];
    unsigned int unload = header[DRV_WORD_UNLOAD];
    int pass = 1;

    (void)argc;
    (void)argv;

    api->print("drivertest: tbdg.to header at 0x70000\n");
    api->print("--------------------------------------\n");

    if (api->exists && !api->exists("C:/sys/drivers/tbdg.to")) {
        api->print("tbdg.to  [FAIL] driver file is missing\n");
        return 1;
    }

    if (magic != EXPECTED_MAGIC) {
        api->print("tbdg.to  [FAIL] bad magic: ");
        print_hex32(api, magic);
        api->putchar('\n');
        pass = 0;
    }
    if (abi != EXPECTED_ABI) {
        api->print("tbdg.to  [FAIL] ABI mismatch: ");
        t_print_u32(api, abi);
        api->putchar('\n');
        pass = 0;
    }
    if (name && !in_window(name)) {
        api->print("tbdg.to  [FAIL] name pointer outside driver window\n");
        pass = 0;
    }
    if (!in_window(init) || !in_window(clear) ||
        !in_window(fill) || !in_window(glyph)) {
        api->print("tbdg.to  [FAIL] required entry point outside driver window\n");
        pass = 0;
    }
    if ((tick && !in_window(tick)) || (irq && !in_window(irq)) ||
        (unload && !in_window(unload))) {
        api->print("tbdg.to  [FAIL] optional entry point outside driver window\n");
        pass = 0;
    }

    if (pass)
        api->print("tbdg.to  [PASS] magic, ABI and entry points valid\n");

    api->print("--------------------------------------\n");
    api->print(pass ? "Result: driver header valid\n" : "Result: validation failed\n");
    return pass ? 0 : 1;
}