#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "tools/counter.h"

#define BC_TRACE_FORMAT_VERSION 0x02;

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
    uint32_t reserved;
} Header;
#pragma pack(pop)

// #pragma pack(push, 1)
typedef struct {
    uint32_t pc_low;
    uint16_t pc_mid;
    thread_counter_t thread_id;
} bc_block_trace_t;
// #pragma pack(pop)

typedef struct {
    uint64_t start;
    uint64_t end;
    uint16_t module_id;
    uint16_t strings_size;
    char strings[];
} bc_module_trace_t;

typedef struct {
    uint32_t sysnum;
    bc_syscall_gateway_t gateway;
} bc_syscall_trace_t;

typedef struct {
    int8_t ordinal;
    bc_syscall_arg_mode_t mode;
    uint64_t value;
    uint64_t size;
} bc_syscall_arg_t;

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
    EV_BBL,
    EV_MODULE,
    EV_SYSCALL_BEGIN,
    EV_SYSCALL_END,
    EV_EXCEPTION
} bc_trace_event_type_t;

typedef struct {
    uint8_t reserved;
    uint8_t type;
    uint16_t count;
} bc_trace_event_header_t;