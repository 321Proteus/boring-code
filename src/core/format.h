#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "tools/counter.h"

#define BC_TRACE_FORMAT_VERSION 0x06

/* Mimic of DrSyscall's drsys_param_mode_t so it's not exposed to boring */
typedef enum {
    BC_ARG_IN      = 0x01,
    BC_ARG_OUT     = 0x02,
    BC_ARG_BOUNDS  = 0x04,
    BC_ARG_RETVAL  = 0x08,
    BC_ARG_INLINED = 0x10,
} bc_syscall_arg_mode_t;

/* Mimic of DrSyscall's drsys_gateway_t so it's not exposed to boring */
typedef enum {
    BC_GATEWAY_UNKNOWN = 0x0,
    BC_GATEWAY_INT = 0x1,      // int 0x80
    BC_GATEWAY_SYSENTER = 0x2, // systenter, x86
    BC_GATEWAY_SYSCALL = 0x3,  // syscall, x64
    BC_GATEWAY_WOW64 = 0x4,    // WOW64 thunk, Windows 32-on-64
    BC_GATEWAY_SVC = 0x5,      // SVC, ARM/AArch64
} bc_syscall_gateway_t;

#pragma pack(push, 1)
typedef struct {
    char magic[4];
    uint8_t version;
    uint8_t arch;
    uint32_t hash;
    uint16_t chunk_size;
    uint32_t flags;
} Header;
#pragma pack(pop)

#define BC_FLAG_COMPRESSED 0x1u
#define BC_FLAGS_UNSET     0xFFFFFFFFu

#pragma pack(push, 1)
typedef struct {
    uint32_t pc_low;
    uint16_t pc_mid;
} bc_block_trace_x64_t;

typedef struct {
    uint32_t pc;
} bc_block_trace_x86_t;
#pragma pack(pop)

/* Versions 2 and 3 */
typedef struct {
    uint32_t pc_low;
    uint16_t pc_mid;
    thread_counter_t thread_id;
} bc_block_trace_legacy_t;

/* Version 5: the thread was recorded in every argument instead of the call, so calls
   without arguments had none */
typedef struct {
    uint16_t def_id;
    uint8_t gateway;
    uint8_t mem_count;
} bc_syscall_trace_v5_t;

/* Versions 2 to 5 */
typedef struct {
    uint64_t value;
    thread_counter_t thread_id;
    int8_t ordinal;
    uint8_t size;
    bc_syscall_arg_mode_t mode;
} bc_syscall_arg_legacy_t;

typedef struct {
    uint64_t start;
    uint64_t end;
    uint16_t module_id;
    uint16_t strings_size;
    char strings[];
} bc_module_trace_t;

typedef struct {
    uint16_t def_id;            // refers to an earlier bc_syscall_def_t
    thread_counter_t thread_id;
    uint8_t gateway;            // bc_syscall_gateway_t
    uint8_t mem_count;          // bc_syscall_mem_t records after the args
} bc_syscall_trace_t;

typedef struct {
    uint32_t sysnum;
    uint16_t def_id;
    uint16_t name_size;
    char name[];
} bc_syscall_def_t;

typedef struct {
    uint64_t value;
    int8_t ordinal;
    uint8_t size;
    bc_syscall_arg_mode_t mode;
} bc_syscall_arg_t;

/* How the captured bytes of a memory argument should be read */
typedef enum {
    BC_MEM_RAW     = 0x0,     // doesnt matter
    BC_MEM_STRING  = 0x1,     // normal characters, possibly null-terminated
    BC_MEM_WSTRING = 0x2,     // wide characters, possibly null-terminated
} bc_syscall_mem_type_t;

/* Most bytes captured from one memory region (larger regions are truncated) */
#define BC_SYSCALL_MEM_MAX 256

/* Memory region read (EV_SYSCALL_BEGIN) or written (EV_SYSCALL_END) by the kernel.
   Variable-length: followed by `captured` bytes of data. One argument can produce several
   records (e.g. an iovec array and each of its buffers), all sharing its ordinal. */
#pragma pack(push, 1)
typedef struct {
    uint64_t addr;
    uint32_t size;            // full region size as reported by the tracer
    uint16_t captured;        // bytes in data, at most BC_SYSCALL_MEM_MAX
    int8_t ordinal;
    uint8_t mode;             // bc_syscall_arg_mode_t
    uint8_t type;             // bc_syscall_mem_type_t
    uint8_t data[];
} bc_syscall_mem_t;
#pragma pack(pop)

typedef struct {
    uint64_t pc;
    uint32_t code;
    thread_counter_t thread_id;
    uint64_t xax, xbx, xcx, xdx;
    uint64_t xsi, xdi, xbp, xsp;
} bc_exception_trace_t;

#pragma pack(push, 1)
typedef struct {
    uint64_t instr_pc;
    uint64_t value;
    uint8_t reg_id;
} bc_value_trace_t;
#pragma pack(pop)

typedef enum {

    /* Full or partial basic block stream */
    EV_BBL,

    /* Kernel module load event */
    EV_MODULE,

    /* Before system call */
    EV_SYSCALL_BEGIN,

    /* After system call */
    EV_SYSCALL_END,

    /* 4 was EV_SYSCALL_MEM (v4) */

    /* Exception or signal */
    EV_EXCEPTION = 5,

    /* Name of a syscall, see bc_syscall_def_t */
    EV_SYSCALL_DEF = 6

} bc_trace_event_type_t;

typedef struct {
    uint8_t reserved;
    uint8_t type;
    uint16_t count;
} bc_trace_event_header_t;