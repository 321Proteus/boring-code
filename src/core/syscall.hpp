#include "core/format.h"
#include <cstdint>
#include <string>

/**
 * @brief System call parameter argument representation
 * @param ordinal the 0-ordered position of the argument in the call, provided by the tracer.
    For DynamoRIO traces, an ordinal of -1 indicates the syscall return value.
 * @param value_pre the argument value before the kernel function execution. On x86, the unused
    bits are automatically zeroed by the tracer.
 * @param value_post the argument value after the kernel function execution. For writable arguments
    (like pass-by-reference) this value might be different than value_pre. For non-writable arguments
    this value is the same as value_pre.
 * @param mode
 */
typedef struct {
    /** */
    uint64_t value_pre;
    uint64_t value_post;
    int8_t ordinal;
    uint8_t size;
    bc_syscall_arg_mode_t mode;
} BCSyscallArg;

/* System call info structure provided for decoupling syscall-specific data (e.g. param counts, types - TBA)
    from instance-specific data (e.g. param values and gateways) which are held in BCSyscall.
*/
struct BCSyscallDef {
    uint32_t sysnum;
    std::string name;
};