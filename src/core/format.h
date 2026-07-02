#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "tools/counter.h"

#define BC_TRACE_FORMAT_VERSION 0x02;

#if defined(_WIN32) || defined(_WIN64)
    #define BC_SYSCALL_MAX_ARGS 20
#elif defined(__linux__) || defined(__APPLE__)
    #define BC_SYSCALL_MAX_ARGS 7
#else
    #error "Unknown platform — define BC_SYSCALL_MAX_ARGS manually"
#endif

/* Mimic of DrSyscall's drsys_param_mode_t so it's not exposed to boring */
typedef enum {
    BC_ARG_IN      = 0x01,
    BC_ARG_OUT     = 0x02,
    BC_ARG_BOUNDS  = 0x04,
    BC_ARG_RETVAL  = 0x08,
    BC_ARG_INLINED = 0x10,
} bc_syscall_arg_mode_t;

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
    int ordinal;
    const char* arg_name;
    const char* type_name;
    uint64_t value;
    uint64_t size;
    bc_syscall_arg_mode_t mode;
} bc_syscall_arg_t;

// #pragma pack(push, 1)
typedef struct {
    uint32_t sysnum;
    const char* name;
    int num_args;
    bool is_pre;
    bc_syscall_arg_t args[BC_SYSCALL_MAX_ARGS];
} bc_syscall_trace_t;
// #pragma pack(pop)

// #pragma pack(push, 1)
typedef struct {
    uint64_t pc;
    uint32_t code;
    thread_counter_t thread_id;
    uint64_t xax, xbx, xcx, xdx;
    uint64_t xsi, xdi, xbp, xsp;
} bc_exception_trace_t;
// #pragma pack(pop)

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