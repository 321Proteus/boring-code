#include "core/format.h"
#include "drsyscall.h"
#include "drvector.h"
#include "main.h"

struct syscall_cb_data_t {
    drvector_t* args;
    bool pre;
    bool is_12;
};

#define MAX_SYSCALL_ARG_COUNT 20

static bool print_arg_cb(drsys_arg_t* arg, void* user_data) {

    struct syscall_cb_data_t* data = (struct syscall_cb_data_t*)user_data;

    if (arg->pre && arg->ordinal == -1) return true; // no retval in pre syscall

    bc_syscall_arg_t* bc_arg = (bc_syscall_arg_t*)dr_global_alloc(sizeof(bc_syscall_arg_t));

    bc_arg->ordinal     = arg->ordinal;
    bc_arg->value       = arg->value64;
    bc_arg->size        = arg->size;
    bc_arg->mode        = (bc_syscall_arg_mode_t)arg->mode;

    if (data->is_12) {
        dr_printf("  [%s] ordinal=%d value64=0x%llx size=%u mode=%d\n",
            data->pre ? "PRE" : "POST",
            arg->ordinal,
            (unsigned long long)arg->value64,
            arg->size,
            arg->mode);

    }
    // printf("\targ %s\n", arg->arg_name);

    drvector_append(data->args, bc_arg);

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

        bc_syscall_trace_t sct;
        sct.sysnum = sysnum;

        drsys_gateway_t gw; drsys_syscall_gateway(&gw);
        sct.gateway = translate_gateway(gw);

        drvector_t args;
        drvector_init(&args, MAX_SYSCALL_ARG_COUNT, false, free_arg_info);

        struct syscall_cb_data_t data = { &args, pre, (sysnum == 12) };

        if (sysnum == 12) dr_printf("\n%s", pre ? "syscall brk\n" : "");

        const char* name;
        drsys_syscall_name(syscall, &name);

        // printf("syscall %s\n", name);

        drsys_iterate_args(drcontext, print_arg_cb, &data);

        bc_trace_event_header_t eh = { 0xFF, (pre ? EV_SYSCALL_BEGIN : EV_SYSCALL_END), args.entries };

        // write syscall sub-header
        write_event(drcontext, &sct, sizeof(bc_syscall_trace_t), eh);
        // write args
        write_vector(drcontext, &args);

    }

    return;
}