#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dr_api.h"
#include "dr_defines.h"
#include "drmemory_framework.h"
#include "drvector.h"
#include "drx.h"
#include "drreg.h"
#include "dr_modules.h"
#include "dr_events.h"
#include "dr_tools.h"
#include "drmgr.h"
#include "main.h"
#include "core/format.h"
#include "record.h"
#include "drsyscall.h"
#include "syscall.h"

static module_counter_t module_count = 0;
static thread_counter_t thread_count = 0;

reg_id_t                tls_raw_base;
uint32_t                tls_raw_offset;

drx_buf_t*              trace_buf;

static void*            write_lock;
void*                   print_lock;
static file_t           out_file;
static file_t           log_file;

static volatile int     trace_size = 0;
static int              max_trace_size = 0; 
static volatile int     limit_reached = false;
static volatile int     thread_exit = false;

static bool             copy_modules = false;
static bool             compress_chunks = false;
static int              tls_idx;
#define TRACE_NAME_SIZE 512
static char             module_path[TRACE_NAME_SIZE + 16];

static drvector_t       syscall_defs;

// The size is kept in front of each block, because dr_global_free needs it
#define ZALLOC_PREFIX 16

static voidpf zalloc_dr(voidpf opaque, uInt items, uInt size) {
    size_t total = (size_t)items * size + ZALLOC_PREFIX;
    byte* p = (byte*)dr_global_alloc(total);
    *(size_t*)p = total;
    return p + ZALLOC_PREFIX;
}

static void zfree_dr(voidpf opaque, voidpf address) {
    byte* p = (byte*)address - ZALLOC_PREFIX;
    dr_global_free(p, *(size_t*)p);
}

static void log_printf(const char* fmt, ...) {
    char buf[1024];
    buf[0] = '\0';

    va_list ap;
    va_start(ap, fmt);
    int len = dr_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (len < 0) {
        buf[sizeof(buf) - 1] = '\0';
        len = (int)strlen(buf);
    }

    dr_write_file(log_file, buf, len);
}

static void write_bbl_chunk(void* drcontext, const void* records, size_t count) {

    if (count == 0) return;

    thread_data_t* data = (thread_data_t*)drmgr_get_tls_field(drcontext, tls_idx);
    bc_trace_event_header_t header = { 0xFF, EV_BBL, (uint16_t)count };

    const void* payload = records;
    uint32_t payload_size = (uint32_t)(count * sizeof(bc_block_trace_t));

    if (compress_chunks) {
        data->zs.next_in = (Bytef*)records;
        data->zs.avail_in = payload_size;
        data->zs.next_out = data->zbuf;
        data->zs.avail_out = data->zbuf_size;

        if (deflate(&data->zs, Z_FINISH) != Z_STREAM_END) DR_ASSERT_MSG(false, "deflate() failed");

        payload = data->zbuf;
        payload_size = data->zbuf_size - data->zs.avail_out;
        deflateReset(&data->zs);
    }

    dr_mutex_lock(write_lock);
    dr_write_file(out_file, &header, sizeof(bc_trace_event_header_t));
    dr_write_file(out_file, &data->virtual_id, sizeof(data->virtual_id));
    if (compress_chunks) dr_write_file(out_file, &payload_size, sizeof(payload_size));
    dr_write_file(out_file, payload, payload_size);
    dr_mutex_unlock(write_lock);

}

static void flush_buf_part(void* drcontext) {

    void* base = drx_buf_get_buffer_base(drcontext, trace_buf);
    void* ptr = drx_buf_get_buffer_ptr(drcontext, trace_buf);
    
    if (ptr == NULL || ptr <= base) return;
    size_t remaining = (byte*)ptr - (byte*)base;
    if (!remaining) return;

    size_t rem_count = (int)(remaining / sizeof(bc_block_trace_t));
    // dr_printf("Flushing %d buffer entries\n", rem_count);

    write_bbl_chunk(drcontext, base, rem_count);

    drx_buf_set_buffer_ptr(drcontext, trace_buf, base);

}

static void free_syscall_def(void* key) {
    dr_global_free(key, sizeof(syscall_key_t));
}

/* Returns the ID of the syscall, writing its definition the first time it's seen.
 * The caller must hold write_lock, so that no thread can use an ID before its
 * definition is in the file. */
static uint16_t get_syscall_def_id(syscall_key_t key, uint32_t sysnum, const char* name) {

    for (uint i=0;i<syscall_defs.entries;i++) {
        const syscall_key_t* k = (const syscall_key_t*)drvector_get_entry(&syscall_defs, i);
        if (k->number == key.number && k->secondary == key.secondary && k->gateway == key.gateway) return i;
    }

    syscall_key_t* stored = (syscall_key_t*)dr_global_alloc(sizeof(syscall_key_t));
    *stored = key;
    uint16_t def_id = (uint16_t)syscall_defs.entries;
    drvector_append(&syscall_defs, stored);

    bc_syscall_def_t def = { sysnum, def_id, (uint16_t)(strlen(name) + 1) };
    bc_trace_event_header_t header = { 0xFF, EV_SYSCALL_DEF, 1 };
    dr_write_file(out_file, &header, sizeof(bc_trace_event_header_t));
    dr_write_file(out_file, &def, offsetof(bc_syscall_def_t, name));
    dr_write_file(out_file, name, def.name_size);

    return def_id;

}

void write_syscall_event(void* drcontext, syscall_key_t key, uint32_t sysnum, const char* name,
    drvector_t* args, drvector_t* mems, bc_trace_event_header_t header) {

    flush_buf_part(drcontext);

    thread_counter_t vid = ((thread_data_t*)drmgr_get_tls_field(drcontext, tls_idx))->virtual_id;
    for (int i=0;i<args->entries;i++) ((bc_syscall_arg_t*)drvector_get_entry(args, i))->thread_id = vid;

    dr_mutex_lock(write_lock);
    bc_syscall_trace_t sct = {
        get_syscall_def_id(key, sysnum, name), (uint8_t)key.gateway, (uint8_t)mems->entries
    };
    dr_write_file(out_file, &header, sizeof(bc_trace_event_header_t));
    dr_write_file(out_file, &sct, sizeof(bc_syscall_trace_t));
    for (int i=0;i<args->entries;i++) dr_write_file(out_file, drvector_get_entry(args, i), sizeof(bc_syscall_arg_t));
    for (int i=0;i<mems->entries;i++) {
        const bc_syscall_mem_t* mem = (const bc_syscall_mem_t*)drvector_get_entry(mems, i);
        dr_write_file(out_file, mem, sizeof(bc_syscall_mem_t) + mem->captured);
    }
    dr_mutex_unlock(write_lock);

}

static const char* get_event_type_name(bc_trace_event_type_t type) {
    switch (type) {
        case EV_BBL:           return "EV_BBL";
        case EV_MODULE:        return "EV_MODULE";
        case EV_SYSCALL_BEGIN: return "EV_SYSCALL_BEGIN";
        case EV_SYSCALL_END:   return "EV_SYSCALL_END";
        case EV_EXCEPTION:     return "EV_EXCEPTION";
        case EV_SYSCALL_DEF:   return "EV_SYSCALL_DEF";
        default:               return "UNKNOWN_EVENT";
    }
}

void write_event(void* drcontext, void* ptr, size_t size, bc_trace_event_header_t header) {
    flush_buf_part(drcontext);

    dr_mutex_lock(write_lock);
    dr_write_file(out_file, &header, sizeof(bc_trace_event_header_t));
    dr_write_file(out_file, ptr, size);
    dr_mutex_unlock(write_lock);
    // dr_printf("Writing event of type %s\n", get_event_type_name(header.type));
    
}

static void on_buf_full(void* drcontext, void* buf_base, size_t size) {

    int count = (int)(size / sizeof(bc_block_trace_t));

    write_bbl_chunk(drcontext, buf_base, count);

    if (max_trace_size > 0 && dr_atomic_add32_return_sum(&trace_size, count) >= max_trace_size) {
        if (dr_atomic_add32_return_sum(&thread_exit, 1) == 1) {
            dr_atomic_store32(&limit_reached, 1);
            dr_fprintf(STDERR, "Limit reached, stopping trace\n");
        }
    }
}
// TODO: Fix close
static void exit_app(void) {
    // if (dr_atomic_add32_return_sum(&thread_exit, 1) != 1) return;
    // dr_abort();
    dr_exit_process(0x0);
}

static void event_thread_init(void* drcontext) {

    thread_counter_t vid = (thread_counter_t)(dr_atomic_add32_return_sum(
        (volatile int *)&thread_count, 1) - 1
    );

    set_tls_vid_shifted(tls_raw_base, tls_raw_offset, vid);

    thread_data_t* data = (thread_data_t*)dr_global_alloc(sizeof(thread_data_t));
    memset(data, 0, sizeof(thread_data_t));
    data->virtual_id = vid;

    if (compress_chunks) {
        data->zs.zalloc = zalloc_dr;
        data->zs.zfree = zfree_dr;
        if (deflateInit(&data->zs, Z_BEST_SPEED) != Z_OK) DR_ASSERT_MSG(false, "deflateInit() failed");
        data->zbuf_size = (uInt)deflateBound(&data->zs, TRACE_CHUNK_SIZE * sizeof(bc_block_trace_t));
        data->zbuf = (byte*)dr_global_alloc(data->zbuf_size);
    }

    drmgr_set_tls_field(drcontext, tls_idx, data);
    
    log_printf("Thread %d (vid %d) init\n", dr_get_thread_id(drcontext), vid);
    dr_fprintf(STDERR, "Thread %d (vid %d) init\n", dr_get_thread_id(drcontext), vid);

}

static void event_thread_exit(void* drcontext) {

    // drx_buf's exit event has already run: it flushed the buffer through
    // on_buf_full and freed it, so it must not be touched here
    thread_data_t* data = (thread_data_t*)drmgr_get_tls_field(drcontext, tls_idx);
    thread_counter_t vid = data->virtual_id;

    log_printf("Thread %d (vid %d) exit\n", dr_get_thread_id(drcontext), vid);
    dr_fprintf(STDERR, "Thread %d (vid %d) exit\n", dr_get_thread_id(drcontext), vid);

    dr_flush_file(log_file);

    if (compress_chunks) {
        deflateEnd(&data->zs);
        dr_global_free(data->zbuf, data->zbuf_size);
    }
    dr_global_free(data, sizeof(thread_data_t));
    drmgr_set_tls_field(drcontext, tls_idx, NULL);
    
}

static void copy_module(int id, const char* name, const char* path) {

    char filename[TRACE_NAME_SIZE + 512];
    snprintf(filename, sizeof(filename), "%s/%04d_%s", module_path, id, name);

    file_t src = dr_open_file(path, DR_FILE_READ);
    if (src == INVALID_FILE) return;

    file_t dst = dr_open_file(filename, DR_FILE_WRITE_REQUIRE_NEW);
    if (dst == INVALID_FILE) {
        dr_close_file(src);
        return;
    }

    char buf[4096];
    ssize_t bytes_read = 0;
    while ((bytes_read = dr_read_file(src, buf, sizeof(buf))) > 0) {
        dr_write_file(dst, buf, bytes_read);
    }

    dr_close_file(src);
    dr_close_file(dst);

}

static void event_module_load(void *drcontext, const module_data_t *info, bool loaded) {

    const char* name = dr_module_preferred_name(info);
    const char* path = info->full_path;
    size_t name_size = strlen(name) + 1;
    size_t path_size = strlen(path) + 1;
    size_t total_size = offsetof(bc_module_trace_t, strings) + name_size + path_size;

    bc_module_trace_t* mod = (bc_module_trace_t*)dr_global_alloc(total_size);

    if (copy_modules) copy_module(module_count, name, path);

    mod->module_id = module_count++;
    mod->start = (uintptr_t)info->start;
    mod->end = (uintptr_t)info->end;
    mod->strings_size = name_size + path_size;
    memcpy(mod->strings, name, name_size);
    memcpy(mod->strings + name_size, path, path_size);

    bc_trace_event_header_t header = { 0xFF, EV_MODULE, 1 };
    write_event(drcontext, mod, total_size, header);

    log_printf(
    "Loaded module %s (#%d)\n\tStart: %llX\n\tEnd: %llX\n\tEP: %p\n\tPath: %s\n\n",
        name, mod->module_id, mod->start, mod->end, info->entry_point, path
    );

    dr_global_free(mod, total_size);

}

static void record_bbl(app_pc pc) {

    void* drcontext = dr_get_current_drcontext();

    bc_block_trace_t tr;
#ifdef X64
    tr.pc_low = (uint32_t)(uintptr_t)pc;
    tr.pc_mid = (uint16_t)((uintptr_t)pc >> 32);
#else
    tr.pc = (uint32_t)(uintptr_t)pc;
#endif

    void* ptr = drx_buf_get_buffer_ptr(drcontext, trace_buf);
    void *base = drx_buf_get_buffer_base(drcontext, trace_buf);
    size_t capacity = drx_buf_get_buffer_size(drcontext, trace_buf);

    if ((byte *)ptr + sizeof(bc_block_trace_t) > (byte *)base + capacity) {
        on_buf_full(drcontext, base, (byte *)ptr - (byte *)base);
        ptr = drx_buf_get_buffer_ptr(drcontext, trace_buf);
    }

    *(bc_block_trace_t*)ptr = tr;
    drx_buf_set_buffer_ptr(drcontext, trace_buf,
        (byte*)ptr + sizeof(bc_block_trace_t)
    );

}

dr_emit_flags_t event_basic_block(void *drcontext, void *tag,
    instrlist_t *bb, instr_t *instr, bool for_trace, bool translating, void *user_data) {

    if (!drmgr_is_first_instr(drcontext, instr)) return DR_EMIT_DEFAULT;

    instr_t* first = instrlist_first_app(bb);
    app_pc pc = instr_get_app_pc(first);

    if (dr_atomic_load32(&limit_reached)) {
        dr_insert_clean_call(drcontext, bb, first,
            (void*)exit_app, false,  0, false);
        return DR_EMIT_DEFAULT;
    }

    // if (no_syscalls && (pc < main_mod_start || pc >= main_mod_end)) return DR_EMIT_DEFAULT;
    emit_inline_record(drcontext, bb, first, pc);

    return DR_EMIT_DEFAULT;
}

static void save_exception(bc_exception_trace_t e, thread_id_t global_id) {

    dr_fprintf(STDERR, "Exception %X\n", e.code);
    log_printf(
        "Thread %d (vid %d) Exception %X at %llX\n"
        "EAX: %llX EBX: %llX ECX: %llX EDX: %llX\n"
        "ESI: %llX EDI: %llX EBP: %llX ESP: %llX\n",
        global_id, e.thread_id, e.code, e.pc,
        e.xax, e.xbx, e.xcx, e.xdx,
        e.xsi, e.xdi, e.xbp, e.xsp);

    bc_trace_event_header_t header = { 0xFF, EV_EXCEPTION, 1 };
    write_event(dr_get_current_drcontext(), &e, sizeof(bc_exception_trace_t), header);

}

#ifdef _WIN32
static bool event_exception(void* drcontext, dr_exception_t* except)
{
    thread_counter_t virtual_id = get_tls_vid(tls_raw_base, tls_raw_offset);
    thread_id_t full_id = dr_get_thread_id(drcontext);
    dr_mcontext_t* mc = except->mcontext;

    bc_exception_trace_t e = {
        (uint64_t)mc->pc,
        except->record->ExceptionCode,
        virtual_id,
        mc->xax, mc->xbx, mc->xcx, mc->xdx,
        mc->xsi, mc->xdi, mc->xbp, mc->xsp
    };

    save_exception(e, full_id);

    return true;
}
#else
static dr_signal_action_t event_signal(void* drcontext, dr_siginfo_t* info) {

    thread_counter_t virtual_id = get_tls_vid(tls_raw_base, tls_raw_offset);
    thread_id_t full_id = dr_get_thread_id(drcontext);
    dr_mcontext_t* mc = info->mcontext;

    bc_exception_trace_t e = {
        (uintptr_t)mc->pc,
        info->sig,
        virtual_id,
        mc->xax, mc->xbx, mc->xcx, mc->xdx,
        mc->xsi, mc->xdi, mc->xbp, mc->xsp
    };

    save_exception(e, full_id);

    return DR_SIGNAL_DELIVER;
}
#endif

static bool event_pre_syscall(void* drcontext, int sysnum) {
    event_syscall_common(drcontext, sysnum, true);
    return true;
}

static void event_post_syscall(void* drcontext, int sysnum) {
    event_syscall_common(drcontext, sysnum, false);   
}

static void event_exit(void) {

    dr_printf("Stopping\n");
    log_printf("App closed\n");
    dr_flush_file(log_file);

    dr_close_file(log_file);
    dr_close_file(out_file);

    dr_mutex_destroy(write_lock);
    dr_mutex_destroy(print_lock);
    drvector_delete(&syscall_defs);

    dr_raw_tls_cfree(tls_raw_offset, 1);
    drx_buf_free(trace_buf);

    drx_exit();
    drreg_exit();
    drmgr_unregister_tls_field(tls_idx);
    drmgr_exit();
    drsys_exit();
}

DR_EXPORT void dr_client_main(client_id_t id, int argc, const char* argv[])
{

#ifdef _WIN32
    dr_enable_console_printing();
#endif

    bool custom_name = false;
    char trace_name[TRACE_NAME_SIZE];
    Header hdr;

    for (int i=0;i<argc;i++) {
        if (strcmp(argv[i], "-o") == 0 && i != argc - 1) {
            custom_name = true;
            if (strlen(argv[i+1]) >= sizeof(trace_name)) {
                dr_fprintf(STDERR, "The output path is too long\n");
                dr_abort();
            }
            strcpy(trace_name, argv[i+1]);
        }
        if (strcmp(argv[i], "-n") == 0 && i != argc - 1) {
            max_trace_size = strtol(argv[i+1], NULL, 10);
        }
        if (strcmp(argv[i], "-c") == 0) {
            copy_modules = true;
        }
        if (strcmp(argv[i], "-z") == 0) {
            compress_chunks = true;
        }
    }

    if (!drmgr_init()) DR_ASSERT_MSG(false, "drmgr_init() failed");
    tls_idx = drmgr_register_tls_field();
    DR_ASSERT_MSG(tls_idx != -1, "drmgr_register_tls_field() failed");
    if (!drx_init()) DR_ASSERT_MSG(false, "drx_init() failed");

    drreg_options_t drreg_opts = { sizeof(drreg_opts), 2, false };
    if (drreg_init(&drreg_opts) != DRREG_SUCCESS) DR_ASSERT_MSG(false, "drreg_init() failed");

    drsys_options_t drsys_opts = { 0 }; drsys_opts.struct_size = sizeof(drsys_options_t);
    drmf_status_t drsys_status = drsys_init(id, &drsys_opts);
    if (drsys_status == DRMF_WARNING_UNSUPPORTED_KERNEL)
        dr_fprintf(STDERR, "Warning: Dr. Syscall does not support this OS version, syscall data may be incomplete\n");
    else if (drsys_status != DRMF_SUCCESS)
        DR_ASSERT_MSG(false, "drsys_init() failed");

    if (!dr_raw_tls_calloc(&tls_raw_base, &tls_raw_offset, 1, 0))
        DR_ASSERT_MSG(false, "Failed to allocate TLS buffer");

    dr_fprintf(STDERR, "tls_raw_base=%d tls_raw_offset=%u\n",
        (int)tls_raw_base, tls_raw_offset
    );

    trace_buf = drx_buf_create_trace_buffer(
        TRACE_CHUNK_SIZE * sizeof(bc_block_trace_t), on_buf_full
    );
    DR_ASSERT_MSG(trace_buf != NULL, "Failed to create the trace buffer");

    write_lock = dr_mutex_create();
    print_lock = dr_mutex_create();
    drvector_init(&syscall_defs, 128, false, free_syscall_def);

    dr_set_client_name("BoringTool Tracer", "http://dynamorio.org/");
    log_file = dr_open_file("boring_log.txt", DR_FILE_WRITE_OVERWRITE);

    module_data_t* main_mod = dr_get_main_module();

    if (main_mod) {

        const char* path = main_mod->full_path;

        log_printf(
        "Starting analysis of target \"%s\"\nArgs: max_trace_size=%d, copy_modules=%s\n", path, max_trace_size, (copy_modules ? "true" : "false"));

        hdr = create_header(path);

        if (!custom_name) sprintf(trace_name, "bctrace_%X.bin", hdr.hash);

    } else {

        hdr = create_header(NULL);

        const char* warning = "Warning: Couldn't find the main module, which probably indicates a broken or obfuscated binary. \
            The checksum has been set to the default value.";
        dr_write_file(log_file, warning, strlen(warning));

        if (!custom_name) sprintf(trace_name, "bctrace.bin");

    }
    dr_free_module_data(main_mod);

    if (copy_modules) {
        dr_snprintf(module_path, sizeof(module_path), "%s.modules", trace_name);
        dr_create_dir(module_path);
    }

    out_file = dr_open_file(trace_name, DR_FILE_WRITE_OVERWRITE | DR_FILE_ALLOW_LARGE);

    if (compress_chunks) hdr.flags |= BC_FLAG_COMPRESSED;
    dr_write_file(out_file, &hdr, sizeof(Header));

    drmgr_register_thread_init_event(event_thread_init);
    drmgr_register_thread_exit_event(event_thread_exit);
    drmgr_register_module_load_event(event_module_load);

    #ifdef _WIN32
        drmgr_register_exception_event(event_exception);
    #else
        drmgr_register_signal_event(event_signal);
    #endif

    drmgr_register_bb_instrumentation_event(
        NULL,
        event_basic_block,
        NULL
    );

    drsys_filter_all_syscalls();
    
    drmgr_register_pre_syscall_event(event_pre_syscall);
    drmgr_register_post_syscall_event(event_post_syscall);

#ifdef _WIN32
    dr_register_exit_event(event_exit);
#else
    drmgr_register_exit_event(event_exit);
#endif
}