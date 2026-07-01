#include "dr_api.h"
#include "dr_tools.h"
#include "drsyscall.h"

bool print_arg_cb(drsys_arg_t* arg, void* user_data) {

    if (arg->ordinal == -1) { // retval
        if (!arg->pre) {
            dr_printf("[Retval] Type %s, value 0x%llX",
                arg->type_name ? arg->type_name : "unknown",
                arg->value64
            );
        }
    } else {
        dr_printf("[Arg #%d] Name: %s, type %s, size: %zu, value 0x%llX",
            arg->ordinal,
            arg->arg_name ? arg->arg_name : "unknown",
            arg->type_name ? arg->type_name : "unknown",
            arg->size, arg->value64
        );
    }

    if (arg->type == DRSYS_TYPE_CSTRING && arg->start_addr != NULL) {
        char buf[512];
        size_t read_bytes;
        if (dr_safe_read(arg->start_addr, sizeof(buf), buf, &read_bytes)) {
            dr_fprintf(STDERR, " -> \"%s\"", buf);
        }
    }

    dr_printf("\n");
    if (arg->ordinal == -1) dr_printf("\n");

    return true;

}