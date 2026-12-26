/* TO API binary module: descriptor and service layout. */
#include "to_api.h"
#include "api_module.h"

_Static_assert(sizeof(struct to_api) == 84u, "update to_api module table size");
_Static_assert(sizeof(struct to_api) == 21u * 4u,
               "to_api table must remain 32-bit fields only");

__attribute__((section(".module_header"), used, aligned(4)))
const struct to_api_module to_api_module_image = {
    .header = {
        .magic = TO_API_MODULE_MAGIC,
        .version = API_MODULE_VERSION,
        .abi = TO_API_ABI,
        .table_size = (unsigned int)sizeof(struct to_api),
        .word_count = (unsigned int)(sizeof(struct to_api) / sizeof(unsigned int)),
        .driver_abi = TO_DRIVER_ABI,
        .header_size = (unsigned int)sizeof(struct to_api_module_header),
        .reserved = 0u,
    },
    .services = {
        0, 0, 0, 0, 0, 0, 0, 0,
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    },
};

__attribute__((used))
unsigned int api_module_entry(void)
{
    return TO_API_ABI;
}
