#include <windows.h>
#include <tlhelp32.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dr_api.h"
#include "dr_config.h"
#include "dr_inject.h"

#ifndef _M_IX86
#error "Only 32-bit targets are suported for now"
#endif

#define CLIENT_ID 0
#define OPTIONS_SIZE 2048

#pragma pack(push, 1)
typedef struct {
    uint8_t  pushad;            // pushad
    uint8_t  restore_op[2];     // mov dword ptr [slot], callback
    uint32_t restore_slot;
    uint32_t restore_value;
    uint8_t  old_protect[2];    // push 0 ; push esp
    uint8_t  old_protect_ptr;
    uint8_t  protect_op;        // push protect
    uint32_t protect;
    uint8_t  size_op[2];        // push 4
    uint8_t  page_op;           // push slot
    uint32_t page;
    uint8_t  vp_op;             // mov eax, VirtualProtect
    uint32_t vp;
    uint8_t  vp_call[2];        // call eax
    uint8_t  vp_pop;            // pop eax (old protection)
    uint8_t  slot_op;           // mov esi, slot
    uint32_t slot;
    uint8_t  save_esp[2];       // mov edi, esp
    uint8_t  loop[6];           // next: mov eax, [esi] ; test eax, eax ; jz done
    uint8_t  args[4];           // push 0 ; push DLL_PROCESS_ATTACH
    uint8_t  base_op;           // push base
    uint32_t base;
    uint8_t  tail[9];           // call eax ; mov esp, edi ; add esi, 4 ; jmp next
    uint8_t  popad;             // done: popad
    uint8_t  jmp_op;            // jmp entry
    uint32_t jmp_rel;
} stub_t;
#pragma pack(pop)

static const stub_t stub_template = {
    .pushad = 0x60,
    .restore_op = { 0xC7, 0x05 },
    .old_protect = { 0x6A, 0x00 }, .old_protect_ptr = 0x54,
    .protect_op = 0x68,
    .size_op = { 0x6A, 0x04 },
    .page_op = 0x68,
    .vp_op = 0xB8, .vp_call = { 0xFF, 0xD0 }, .vp_pop = 0x58,
    .slot_op = 0xBE,
    .save_esp = { 0x8B, 0xFC },
    .loop = { 0x8B, 0x06, 0x85, 0xC0, 0x74, offsetof(stub_t, popad) - offsetof(stub_t, args) },
    .args = { 0x6A, 0x00, 0x6A, DLL_PROCESS_ATTACH },
    .base_op = 0x68,
    .tail = { 0xFF, 0xD0, 0x8B, 0xE7, 0x83, 0xC6, 0x04,
              0xEB, (uint8_t)(offsetof(stub_t, loop) - offsetof(stub_t, popad)) },
    .popad = 0x61,
    .jmp_op = 0xE9,
};

static bool fail(const char* what) {
    fprintf(stderr, "tlsrun: %s (error %lu)\n", what, GetLastError());
    return false;
}

static bool read_mem(HANDLE process, uint32_t addr, void* out, size_t size) {
    SIZE_T done;
    return ReadProcessMemory(process, (void*)addr, out, size, &done) && done == size;
}

static bool write_mem(HANDLE process, uint32_t addr, const void* data, size_t size) {
    SIZE_T done;
    return WriteProcessMemory(process, (void*)addr, data, size, &done) && done == size;
}

/* The process must be suspended and not have run yet, so it has exactly one thread */
static HANDLE open_main_thread(DWORD pid) {
    HANDLE thread = NULL;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return NULL;

    THREADENTRY32 entry = { .dwSize = sizeof(entry) };
    for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != pid) continue;
        thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, entry.th32ThreadID);
        break;
    }

    CloseHandle(snapshot);
    return thread;
}

static bool defer_callbacks(HANDLE process, HANDLE thread) {

    // Before the first instruction runs, EAX is the entry point and EBX the PEB
    CONTEXT ctx = { .ContextFlags = CONTEXT_INTEGER };
    if (!GetThreadContext(thread, &ctx)) return fail("can't read the thread context");

    uint32_t base;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    if (!read_mem(process, ctx.Ebx + 8, &base, sizeof(base)) ||
        !read_mem(process, base, &dos, sizeof(dos)) ||
        !read_mem(process, base + dos.e_lfanew, &nt, sizeof(nt))) return fail("can't read the PE headers");

    uint32_t entry = base + nt.OptionalHeader.AddressOfEntryPoint;
    if (nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC || ctx.Eax != entry)
        return fail("unexpected initial state, is this a native 32-bit program?");

    IMAGE_DATA_DIRECTORY dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    IMAGE_TLS_DIRECTORY32 tls = { 0 };
    uint32_t callback = 0;
    if (dir.VirtualAddress && !read_mem(process, base + dir.VirtualAddress, &tls, sizeof(tls)))
        return fail("can't read the TLS directory");

    uint32_t slot = tls.AddressOfCallBacks;
    if (slot && !read_mem(process, slot, &callback, sizeof(callback))) return fail("can't read the TLS callbacks");

    if (!callback) {
        fprintf(stderr, "tlsrun: no TLS callbacks, running normally\n");
        return true;
    }

    MEMORY_BASIC_INFORMATION info;
    DWORD old;
    if (!VirtualQueryEx(process, (void*)slot, &info, sizeof(info))) return fail("can't query the callback array");
    bool exec = (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
    if (!VirtualProtectEx(process, (void*)slot, sizeof(slot), exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old))
        return fail("can't unprotect the callback array");

    const uint32_t zero = 0;
    if (!write_mem(process, slot, &zero, sizeof(zero))) return fail("can't clear the callback array");

    uint32_t stub_addr = (uint32_t)VirtualAllocEx(process, NULL, sizeof(stub_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!stub_addr) return fail("can't allocate the stub");

    stub_t stub = stub_template;
    stub.restore_slot = stub.page = stub.slot = slot;
    stub.restore_value = callback;
    stub.protect = old;
    stub.vp = (uint32_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualProtect");
    stub.base = base;
    stub.jmp_rel = entry - (stub_addr + sizeof(stub_t));

    if (!write_mem(process, stub_addr, &stub, sizeof(stub)) ||
        !VirtualProtectEx(process, (void*)stub_addr, sizeof(stub), PAGE_EXECUTE_READ, &old)) return fail("can't write the stub");

    ctx.Eax = stub_addr;
    if (!SetThreadContext(thread, &ctx)) return fail("can't redirect the main thread");

    fprintf(stderr, "tlsrun: deferred TLS callbacks at %08X (first %08X), stub %08X, entry %08X\n",
        slot, callback, stub_addr, entry);
    return true;

}

/* DynamoRIO splits the client options on spaces, so the ones with spaces need quotes.
 * They must be single ones: the options as a whole get wrapped in double quotes */
static bool append_option(char* options, const char* arg) {
    size_t used = strlen(options);
    const char* format = strpbrk(arg, " \t") ? "%s'%s'" : "%s%s";
    int written = snprintf(options + used, OPTIONS_SIZE - used, format, used ? " " : "", arg);

    return written >= 0 && (size_t)written < OPTIONS_SIZE - used;
}

static int usage(void) {
    fprintf(stderr,
        "Usage: tlsrun [-dr <DynamoRIO dir>] [-ops \"<DynamoRIO options>\"] -c <client.dll> [client options] -- <program> [args]\n"
        "The DynamoRIO directory defaults to C:\\drio\n");
    return 1;
}

/** @brief Runs a 32-bit program under DynamoRIO so that its startup TLS callbacks get traced.
 *
 * On Windows, DynamoRIO takes over after the loader has finished, which is after the TLS
 * callbacks were called for DLL_PROCESS_ATTACH. To move them under DynamoRIO:
 *   1. the process is created suspended and the first entry of its callback array is zeroed
 *      in memory, so the loader finds no callbacks to call
 *   2. the main thread's start address is redirected to a stub
 *   3. the stub, already running under DynamoRIO, restores the entry, calls the callbacks
 *      like the loader would, and jumps to the real entry point
 * The file on disk isn't modified.
 */
int main(int argc, const char* argv[]) {

    const char* dr_root = "C:\\drio";
    const char* dr_options = "";
    const char* client = NULL;
    char client_options[OPTIONS_SIZE] = "";

    int i = 1;
    
    for (;i<argc && !client;i++) {
        if (i + 1 >= argc) return usage();
        if (strcmp(argv[i], "-dr") == 0) dr_root = argv[++i];
        else if (strcmp(argv[i], "-ops") == 0) dr_options = argv[++i];
        else if (strcmp(argv[i], "-c") == 0) client = argv[++i];
        else return usage();
    }

    for (;i<argc && strcmp(argv[i], "--") != 0;i++) {
        if (!append_option(client_options, argv[i])) {
            fprintf(stderr, "tlsrun: the client options are too long\n");
            return 1;
        }
    }

    if (!client || i + 1 >= argc) return usage();

    char client_path[MAX_PATH], app_path[MAX_PATH], dr_path[MAX_PATH], dr_dll[MAX_PATH + 32];
    const char** app_argv = &argv[i + 1];
    if (!GetFullPathNameA(client, MAX_PATH, client_path, NULL) ||
        !GetFullPathNameA(app_argv[0], MAX_PATH, app_path, NULL) ||
        !GetFullPathNameA(dr_root, MAX_PATH, dr_path, NULL)) return fail("bad path"), 1;
    snprintf(dr_dll, sizeof(dr_dll), "%s\\lib32\\release\\dynamorio.dll", dr_path);

    const char* files[] = { client_path, app_path, dr_dll };
    for (int f=0;f<3;f++) {
        if (GetFileAttributesA(files[f]) == INVALID_FILE_ATTRIBUTES) {
            fprintf(stderr, "tlsrun: %s not found\n", files[f]);
            return 1;
        }
    }

    void* data = NULL;
    int error = dr_inject_process_create(app_path, app_argv, &data);

    if (error == ERROR_IMAGE_MACHINE_TYPE_MISMATCH_EXE) {
        fprintf(stderr, "tlsrun: %s is not a 32-bit program\n", app_path);
        dr_inject_process_exit(data, true);
        return 1;
    }

    if (error != 0) {
        fprintf(stderr, "tlsrun: can't start %s (error %d)\n", app_path, error);
        return 1;
    }

    bool ok = false;
    const char* name = dr_inject_get_image_name(data);
    process_id_t pid = dr_inject_get_process_id(data);
    HANDLE thread = open_main_thread((DWORD)pid);

    dr_config_status_t status = dr_register_process(name, pid, false, dr_path,
        DR_MODE_CODE_MANIPULATION, false, DR_PLATFORM_32BIT, dr_options);
    if (status == DR_SUCCESS) status = dr_register_client(name, pid, false, DR_PLATFORM_32BIT,
        CLIENT_ID, 0, client_path, client_options);

    if (status != DR_SUCCESS) fprintf(stderr, "tlsrun: can't configure DynamoRIO (status %d)\n", status);
    else if (!thread) fail("can't open the main thread");
    else if (!defer_callbacks(dr_inject_get_process_handle(data), thread)) {}
    else if (!dr_inject_process_inject(data, false, dr_dll)) fail("injection failed");
    else if (!dr_inject_process_run(data)) fail("can't resume the process");
    else ok = true;

    if (thread) CloseHandle(thread);
    if (ok) dr_inject_wait_for_child(data, 0);

    int exit_code = dr_inject_process_exit(data, !ok);
    dr_unregister_process(name, pid, false, DR_PLATFORM_32BIT);

    return ok ? exit_code : 1;

}
