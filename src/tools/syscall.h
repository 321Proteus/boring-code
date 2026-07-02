#include "drsyscall.h"

bool print_arg_cb(drsys_arg_t* arg, void* user_data);
void event_syscall_common(void* drcontext, int sysnum, bool pre);