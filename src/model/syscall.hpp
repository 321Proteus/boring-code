#include "format/format.h"
#include <cstdint>
#include <string>
#include <vector>

/**
 * @brief System call parameter argument representation
 * @param ordinal the 0-ordered position of the argument in the call, provided by the tracer.
    For DynamoRIO traces, an ordinal of -1 indicates the syscall return value
 * @param value_pre the argument value before the kernel function execution. On x86, the unused
    bits are automatically zeroed by the tracer
 * @param value_post the argument value after the kernel function execution. For writable arguments
    (like pass-by-reference) this value might be different than value_pre. For non-writable arguments
    this value is the same as value_pre
 * @param mode how is it passed
 */
typedef struct {
    /** */
    uint64_t value_pre;
    uint64_t value_post;
    int8_t ordinal;
    uint8_t size;
    bc_syscall_arg_mode_t mode;
} BCSyscallArg;

/**
 * @brief Memory region the kernel read (before the call) or wrote (after it)
 * @param addr start of the region in the traced process
 * @param size full size of the region, which may exceed data.size()
 * @param data the captured bytes, at most BC_SYSCALL_MEM_MAX
 * @param ordinal the argument the region was reached through. Several regions can share one
    (e.g. an iovec array and each of its buffers).
 * @param pre whether the region was captured before the call (read by the kernel) or after it
 */
struct BCSyscallMem {
    uint64_t addr;
    uint32_t size;
    std::vector<uint8_t> data;
    int8_t ordinal;
    bool pre;
    bc_syscall_arg_mode_t mode;
    bc_syscall_mem_type_t type;
};

inline std::string preview_syscall_mem(const BCSyscallMem& mem, size_t max_chars = 48) {

    static const char* digits = "0123456789abcdef";
    std::string out;
    bool cut = mem.data.size() < mem.size;

    if (mem.type == BC_MEM_RAW) {
        for (size_t i = 0; i < mem.data.size(); i++) {
            if (out.size() + 3 > max_chars) { cut = true; break; }
            if (i) out += ' ';
            out += digits[mem.data[i] >> 4];
            out += digits[mem.data[i] & 0xF];
        }
        return cut ? out + " ..." : out;
    }

    size_t step = (mem.type == BC_MEM_WSTRING) ? 2 : 1;
    out += '"';

    for (size_t i = 0; i + step <= mem.data.size(); i += step) {
        unsigned c = mem.data[i];
        if (step == 2) c |= (unsigned)mem.data[i + 1] << 8;
        if (c == 0) {
            cut = i + step < mem.size;
            break;
        }
        if (out.size() + 4 > max_chars) {
            cut = true;
            break;
        }

        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c >= 0x20 && c < 0x7F) out += (char)c;
        else if (c < 0x100) { out += "\\x"; out += digits[c >> 4]; out += digits[c & 0xF]; }
        else out += '?';
    }

    out += '"';
    return cut ? out + "..." : out;
}

/* System call info structure provided for decoupling syscall-specific data (e.g. param counts, types - TBA)
    from instance-specific data (e.g. param values and gateways) which are held in BCSyscall.
*/
struct BCSyscallDef {
    uint32_t sysnum;
    std::string name;
};