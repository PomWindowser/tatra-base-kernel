/*
 * drivertest.tat - Inspect C:/sys/drivers/tbgd.to (or a given .to path) on disk.
 * Usage: drivertest [path]
 */
#include "tools_common.h"

#define DEFAULT_DRIVER_PATH "C:/sys/drivers/tbgd.to"
#define HEADER_PEEK_BYTES   64u

static void print_hex_bytes(struct tat_api *api, const unsigned char *buf,
                            unsigned int len)
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned int i;

    for (i = 0; i < len; i++) {
        unsigned char b = buf[i];
        api->putchar(hex[(b >> 4) & 0xFu]);
        api->putchar(hex[b & 0xFu]);
        if (i + 1u < len)
            api->putchar(' ');
        if ((i + 1u) % 16u == 0u && i + 1u < len)
            api->putchar('\n');
    }
    api->putchar('\n');
}

static unsigned int read_u32_le(const unsigned char *p)
{
    return (unsigned int)p[0] |
           ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *path = DEFAULT_DRIVER_PATH;
    unsigned char hdr[HEADER_PEEK_BYTES];
    unsigned int size = 0;
    unsigned int i;
    int got;
    int all_zero = 1;

    if (argc >= 2 && argv[1] && argv[1][0])
        path = argv[1];

    api->print("Tatra OS real driver inspection\n");
    api->print("Target: ");
    api->print(path);
    api->putchar('\n');

    if (!api->file_size || !api->read_at) {
        api->print("[FAIL] Required file_size / read_at APIs missing\n");
        return 1;
    }

    if (api->exists && !api->exists(path)) {
        api->print("[FAIL] Driver file does not exist\n");
        return 1;
    }
    api->print("[PASS] File lookup passed\n");

    size = api->file_size(path);
    if (size == 0) {
        api->print("[FAIL] Driver file size is 0 bytes (missing or empty)\n");
        return 1;
    }
    api->print("[PASS] File size: ");
    t_print_u32(api, size);
    api->print(" bytes\n");

    for (i = 0; i < HEADER_PEEK_BYTES; i++)
        hdr[i] = 0;

    got = api->read_at(path, 0, hdr, HEADER_PEEK_BYTES);
    if (got <= 0) {
        api->print("[FAIL] Failed to read header bytes from driver file\n");
        return 1;
    }

    for (i = 0; i < (unsigned int)got; i++) {
        if (hdr[i] != 0) {
            all_zero = 0;
            break;
        }
    }
    if (all_zero) {
        api->print("[FAIL] First ");
        t_print_u32(api, (unsigned int)got);
        api->print(" bytes are all zero\n");
        return 1;
    }
    api->print("[PASS] Read ");
    t_print_u32(api, (unsigned int)got);
    api->print(" header bytes\n");

    if (got >= 4) {
        api->print("First u32 (LE): 0x");
        t_print_u32(api, read_u32_le(hdr));
        api->putchar('\n');
    }

    api->print("Header dump:\n");
    print_hex_bytes(api, hdr, (unsigned int)got);
    return 0;
}