#include "core/format.h"
#include "drsyscall.h"
#include "drvector.h"
#include "main.h"

struct syscall_cb_data_t {
    drvector_t* args;
    drvector_t* mems;
    bool pre;
};

#define MAX_SYSCALL_ARG_COUNT 20

static bool set_arg_cb(drsys_arg_t* arg, void* user_data) {

    struct syscall_cb_data_t* data = (struct syscall_cb_data_t*)user_data;

    if (arg->pre && arg->ordinal == -1) return true; // no retval in pre syscall

    bc_syscall_arg_t* bc_arg = (bc_syscall_arg_t*)dr_global_alloc(sizeof(bc_syscall_arg_t));

    bc_arg->ordinal     = arg->ordinal;
    bc_arg->value       = arg->value64;
    bc_arg->size        = arg->size;
    bc_arg->mode        = (bc_syscall_arg_mode_t)arg->mode;

    drvector_append(data->args, bc_arg);

    return true;

}

static bc_syscall_mem_type_t translate_mem_type(drsys_param_type_t type) {
    switch (type) {
    case DRSYS_TYPE_CSTRING:
    case DRSYS_TYPE_CARRAY:   return BC_MEM_STRING;
    case DRSYS_TYPE_CWSTRING:
    case DRSYS_TYPE_CWARRAY:  return BC_MEM_WSTRING;
    default:                  return BC_MEM_RAW;
    }
}

/* Every record is allocated at the full capacity, so it can be freed without its length */
#define MEM_RECORD_ALLOC_SIZE (sizeof(bc_syscall_mem_t) + BC_SYSCALL_MEM_MAX)

static bool set_memarg_cb(drsys_arg_t* arg, void* user_data) {

    struct syscall_cb_data_t* data = (struct syscall_cb_data_t*)user_data;

    if (!(arg->mode & (arg->pre ? DRSYS_PARAM_IN : DRSYS_PARAM_OUT))) return true;
    if (arg->start_addr == NULL) return true;

    if (data->mems->entries >= UINT8_MAX) return false;

    bc_syscall_mem_t* mem = (bc_syscall_mem_t*)dr_global_alloc(MEM_RECORD_ALLOC_SIZE);

    mem->addr     = (uint64_t)(ptr_uint_t)arg->start_addr;
    mem->size     = arg->size > UINT32_MAX ? UINT32_MAX : (uint32_t)arg->size;
    mem->ordinal  = (int8_t)arg->ordinal;
    mem->mode     = (uint8_t)arg->mode;
    mem->type     = (uint8_t)translate_mem_type(arg->type);

    size_t read = 0;
    dr_safe_read(arg->start_addr, arg->size < BC_SYSCALL_MEM_MAX ? arg->size : BC_SYSCALL_MEM_MAX,
        mem->data, &read);
    mem->captured = (uint16_t)read;

    drvector_append(data->mems, mem);

    return true;

}

static void free_arg_info(void *data) {
    if (data != NULL) dr_global_free(data, sizeof(bc_syscall_arg_t));
}

static void free_mem_info(void* data) {
    if (data != NULL) dr_global_free(data, MEM_RECORD_ALLOC_SIZE);
}

static bc_syscall_gateway_t translate_gateway(drsys_gateway_t gw) {
    switch (gw) {
    case DRSYS_GATEWAY_INT:      return BC_GATEWAY_INT;
    case DRSYS_GATEWAY_SYSENTER: return BC_GATEWAY_SYSENTER;
    case DRSYS_GATEWAY_SYSCALL:  return BC_GATEWAY_SYSCALL;
#ifdef WINDOWS
    case DRSYS_GATEWAY_WOW64:    return BC_GATEWAY_WOW64;
#endif
    case DRSYS_GATEWAY_SVC:      return BC_GATEWAY_SVC;
    default:                     return BC_GATEWAY_UNKNOWN;
    }
}

void event_syscall_common(void* drcontext, int sysnum, bool pre) {

    drsys_syscall_t* syscall;

    if (drsys_cur_syscall(drcontext, &syscall) == DRMF_SUCCESS) {

        drsys_gateway_t gw; drsys_syscall_gateway(&gw);

        syscall_key_t key = { sysnum, 0, translate_gateway(gw) };
        drsys_sysnum_t full_num;
        if (drsys_syscall_number(syscall, &full_num) == DRMF_SUCCESS) {
            key.number = full_num.number;
            key.secondary = full_num.secondary;
        }

        drvector_t args, mems;
        drvector_init(&args, MAX_SYSCALL_ARG_COUNT, false, free_arg_info);
        drvector_init(&mems, MAX_SYSCALL_ARG_COUNT, false, free_mem_info);

        struct syscall_cb_data_t data = { &args, &mems, pre };

        const char* name = NULL;
        if (drsys_syscall_name(syscall, &name) != DRMF_SUCCESS || name == NULL) name = "";

        drsys_iterate_args(drcontext, set_arg_cb, &data);
        drsys_iterate_memargs(drcontext, set_memarg_cb, &data);

        bc_trace_event_header_t eh = { 0xFF, (pre ? EV_SYSCALL_BEGIN : EV_SYSCALL_END), args.entries };

        write_syscall_event(drcontext, key, sysnum, name, &args, &mems, eh);
        drvector_delete(&args); // also frees the entries through free_arg_info
        drvector_delete(&mems); // and through free_mem_info

    }

    return;
}