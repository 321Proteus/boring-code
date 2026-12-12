#include "core/format.h"
#include "drsyscall.h"
#include "drvector.h"
#include "main.h"

struct syscall_cb_data_t {
    drvector_t* args;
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

    // if (arg->sysnum == 12) {
    //     dr_printf("  [%s] ordinal=%d value64=0x%llx size=%u mode=%d\n",
    //         data->pre ? "PRE" : "POST",
    //         arg->ordinal,
    //         (unsigned long long)arg->value64,
    //         arg->size,
    //         arg->mode);

    // }

    drvector_append(data->args, bc_arg);

    return true;

}

static bool set_memarg_cb(drsys_arg_t* arg, void* user_data) {

    const int BUF_LIMIT = 64;

    if (arg->pre && arg->ordinal == -1) return true; // no retval in pre syscall

    if (arg->type == DRSYS_TYPE_CSTRING || arg->type == DRSYS_TYPE_CARRAY) {

        char* buf = dr_global_alloc(BUF_LIMIT);
        dr_safe_read(arg->start_addr, BUF_LIMIT, buf, NULL);
        buf[BUF_LIMIT-1] = '\0';

        dr_printf("Syscall %d memarg type %d: \"%s%s\" (size %d)\n", 
            arg->sysnum, arg->type, buf, (arg->size >= BUF_LIMIT ? "..." : ""), arg->size
        );
        
        dr_global_free(buf, BUF_LIMIT);
    }

    // bc_syscall_mem_t* memarg = (bc_syscall_mem_t*)dr_global_alloc(sizeof())
    return true;

}

static void free_arg_info(void *data) {
    if (data != NULL) dr_global_free(data, sizeof(bc_syscall_arg_t));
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

        drvector_t args;
        drvector_init(&args, MAX_SYSCALL_ARG_COUNT, false, free_arg_info);

        struct syscall_cb_data_t data = { &args, pre };

        const char* name = NULL;
        if (drsys_syscall_name(syscall, &name) != DRMF_SUCCESS || name == NULL) name = "";

        drsys_iterate_args(drcontext, set_arg_cb, &data);

        bc_trace_event_header_t eh = { 0xFF, (pre ? EV_SYSCALL_BEGIN : EV_SYSCALL_END), args.entries };

        write_syscall_event(drcontext, key, sysnum, name, &args, eh);
        drvector_delete(&args); // also frees the entries through free_arg_info

        drsys_iterate_memargs(drcontext, set_memarg_cb, NULL);

    }

    return;
}