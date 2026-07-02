#include "core/format.h"
#include "drsyscall.h"
#include "main.h"

bool print_arg_cb(drsys_arg_t* arg, void* user_data) {
    
    bc_syscall_trace_t* sct = (bc_syscall_trace_t*)user_data;
    bc_syscall_arg_t* bc_arg = &sct->args[sct->num_args++];

    if (sct->is_pre && arg->ordinal == -1) return true; // no retval in pre syscall

    bc_arg->ordinal     = arg->ordinal;
    bc_arg->arg_name    = arg->arg_name;
    bc_arg->type_name   = arg->type_name;
    bc_arg->value       = arg->value64;
    bc_arg->size        = arg->size;
    bc_arg->mode        = (bc_syscall_arg_mode_t)arg->mode;

    return true;

}

void event_syscall_common(void* drcontext, int sysnum, bool pre) {

    drsys_syscall_t* syscall;

    if (drsys_cur_syscall(drcontext, &syscall) == DRMF_SUCCESS) {

        bc_syscall_trace_t sct;
        sct.sysnum = sysnum;
        drsys_syscall_name(syscall, &sct.name);
        sct.is_pre = pre;
        sct.num_args = 0; // to be filled in print_arg_cb

        drsys_iterate_args(drcontext, print_arg_cb, &sct);

        bc_trace_event_header_t eh = { 0xFF, (pre ? EV_SYSCALL_BEGIN : EV_SYSCALL_END), 1 };

        write_event(drcontext, &sct, sizeof(bc_syscall_trace_t) + sct.num_args * sizeof(bc_syscall_arg_t), eh);

    }

    return;
}