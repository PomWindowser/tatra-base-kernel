/*
 * api_module.h - On-disk binary descriptors for the two public API contracts.
 *
 * The kernel reads C:/sys/api/tat_api.tat and C:/sys/api/to_api.tat as flat
 * compiled module images. Each image starts with these fields, followed by the
 * compiled module code. The loader rejects missing, truncated, source-text or
 * mismatched artifacts instead of falling back to built-in tables.
 *
 * Author: PomWindowser, 2026
 */
#ifndef TAT_API_MODULE_H
#define TAT_API_MODULE_H

#define TAT_API_MODULE_MAGIC   0x49504154u /* little endian bytes "TAPI" */
#define TO_API_MODULE_MAGIC    0x49504F54u /* little endian bytes "TOPI" */
#define API_MODULE_VERSION     1u
#define TAT_API_MODULE_THUNKS  82u
#define TO_API_MODULE_WORDS    21u

struct tat_api_module_header {
    unsigned int magic;
    unsigned int version;
    unsigned int abi;
    unsigned int table_size;
    unsigned int word_count;
    unsigned int last_syscall;
    unsigned int header_size;
    unsigned int reserved;
};

struct to_api_module_header {
    unsigned int magic;
    unsigned int version;
    unsigned int abi;
    unsigned int table_size;
    unsigned int word_count;
    unsigned int driver_abi;
    unsigned int header_size;
    unsigned int reserved;
};

/* The module body is executable contract data. The kernel copies the thunk
 * bytes into every user slot and takes each syscall number from this table. */
struct tat_api_module {
    struct tat_api_module_header header;
    unsigned int syscalls[TAT_API_MODULE_THUNKS];
    unsigned char thunk[10];
};

/* TO API modules store one service number per table word. Zero marks a data
 * word the kernel fills in itself; 1..13 name the port/display handlers. */
struct to_api_module {
    struct to_api_module_header header;
    unsigned int services[TO_API_MODULE_WORDS];
};

#endif /* TAT_API_MODULE_H */
