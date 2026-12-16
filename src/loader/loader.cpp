#include "loader/loader.hpp"
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ios>
#include <ostream>
#include <unordered_map>
#include <cstddef>
#include <iostream>
#include <fstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>
#include "format/format.h"
#include "model/object.hpp"
#include "model/view.hpp"
#include "util/overload.hpp"

#include "model/database.hpp"
#include "model/address.hpp"

BCTrace inflate(const BCDatabase& db, const BCTrace& flat, const BCTrace& src, BCStatusViewModel& sv) {
    
    BCTrace out;
    out.steps.reserve(src.size());
    
    auto matches_body = [&](int start, const BCLoop* lp) -> bool {
        for (int j=0;j<lp->raw_body.size();j++) {
            if (start+j >= src.steps.size()) return false;
            const BCObjectId* el = std::get_if<BCObjectId>(&src.steps[start+j]);
            if (!el) return false;
            if (*el != lp->raw_body[j]) return false;
        }
        return true;
    };

    sv.setup_job("Re-inflating loops", flat.size());
    int si = 0;
    int ti = 0;

    while (ti < flat.size()) {
        std::visit(Overload {

            [&](BCObjectId id) {
                if (id.type() == BCObjectType::Loop) {
                    BCLoop* loop = db.store.get_loop(id);
                    int loop_size = loop->raw_body.size();
                    int it_count = 0;
                    while (si + loop_size <= (int)src.size() &&
                        matches_body(si, loop)) {
                        it_count++;
                        si += loop_size;
                    }

                    out.push_loop(loop->id, it_count);
                    ti++;

                } else {
                    out.push_object(id);
                    si++;
                    ti++;
                }
            },

            [&](BCLoopInstance li) {
                out.push_loop(li);
                si += db.store.get_loop(li.loop_id)->raw_body.size() * li.iterations;
                ti++;
            }

        }, flat.steps[ti]);
        sv.update_job_progress(si);
    }

    return out;
}


// Glues objects that always follow each other into blocks. The list is taken over, to free it on return
BCTrace build_chains(BCDatabase& db, std::vector<BCObjectId> flat, const std::vector<BCThreadSpan>& threads,
        BCStatusViewModel& sv) {

    map_successors(db, flat, threads, sv);

    std::unordered_set<BCObjectId> first_steps, last_steps;
    for (size_t k=0;k<threads.size();k++) {
        const size_t end = k + 1 < threads.size() ? threads[k+1].begin : flat.size();
        first_steps.insert(flat[threads[k].begin]);
        last_steps.insert(flat[end - 1]);
    }

    sv.setup_job("Scanning for constant successors", db.next_map.size());
    uint64_t cs_progress = 0;

    std::unordered_map<BCObjectId, BCObjectId> glue;
    for (auto const& [src, targets] : db.next_map) {
        if (targets.size() == 1) {
            BCObjectId dst = targets.begin()->first;
            if (src == dst || last_steps.count(src) || first_steps.count(dst)) continue;
            
            if (db.prev_map[dst].size() == 1) {
                BCAddr src_bbl = db.store.get(src)->primary_addr();
                BCAddr dst_bbl = db.store.get(dst)->primary_addr();
                if (db.store.get_module_by_addr(src_bbl) == db.store.get_module_by_addr(dst_bbl))
                    glue[src] = dst;
            }
        }
        sv.update_job_progress(cs_progress++);
    }
    sv.update_job_progress(db.next_map.size());

    std::unordered_map<BCObjectId, BCObjectId> blk_starts;
    uint32_t new_blocks = 0;

    std::unordered_set<BCObjectId> has_incoming_glue;
    for (auto const& [src, dst] : glue) {
        has_incoming_glue.insert(dst);
    }

    sv.setup_job("Generating block definitions", glue.size());
    uint64_t bd_progress = 0;

    for (auto const& [src, dst] : glue) {
        if (!has_incoming_glue.count(src)) {

            std::vector<BCObject*> members;
            BCObjectId curr = src;

            while (glue.count(curr)) {
                members.push_back(db.store.get(curr));
                curr = glue[curr];
            }

            members.push_back(db.store.get(curr));

            auto res = db.store.insert_block("", members);
            blk_starts[src] = res.id;

            new_blocks++;

        }
        sv.update_job_progress(bd_progress++);
    }

    sv.update_job_progress(glue.size());
    sv.setup_job("Optimizing trace", flat.size());
    BCTrace trace;
    trace.steps.reserve(flat.size());   // only the pages that get written take up memory
    
    size_t span = 0;
    for (size_t i=0;i<flat.size();) {
        BCObjectId curr = flat[i];
        if (span < threads.size() && i == threads[span].begin)
            trace.threads.push_back({ threads[span++].thread, trace.size() });

        if (glue.count(curr)) {
            BCBlock* block = db.store.get_block(blk_starts[curr]);
            trace.push_object(block->id);
            i += block->members.size();
        } else {
            trace.push_object(curr);
            i++;
        }
        sv.update_job_progress(i);
    }

    printf("Found %d new blocks and merged %zu lines of trace\n", new_blocks, trace.size());

    sv.update_job_progress(flat.size());
    
    return trace;

}

BCTrace deloop(BCDatabase& db, BCTrace t, BCStatusViewModel& sv) {
    uint32_t loop_id = db.store.loops().size() + 1;
    sv.setup_job("Collapsing loops", MAX_LOOP_SIZE * 100);
    for (int s=1;s<=MAX_LOOP_SIZE;s++) {
        std::vector<BCObjectId> flat = flatten(t);
        BCTrace stage;
        const uint64_t n = flat.size();
        stage.steps.reserve(n);
        int total_its = 0;
        int i = 0;
        int loops_found = 0;
        int instances_found = 0;
        const BCObjectId* data = flat.data();
        uint64_t next_report = 0;

        // A loop does not reach from one thread into the next
        for (size_t span = 0; span < t.threads.size(); span++) {
            stage.threads.push_back({ t.threads[span].thread, stage.size() });
            const int end = (int)t.span_end(span);

            while (i < end) {
                if (i + 2*s <= end &&
                    memcmp(data + i, data + i+s, s * sizeof(BCObjectId)) == 0) {
                    int is = i;
                    int ic = 1;
                    while (i + (ic+1)*s <= end &&
                        memcmp(data+is, data + i + ic*s, s * sizeof(BCObjectId)) == 0) ic++;
                    instances_found++;
                    total_its += (ic - 1);
                    if (ic >= MIN_LOOP_THRESHOLD) {
                        auto res = db.store.insert_loop("", data+is, data+is+s);
                        stage.push_loop(res.id, ic);
                        if (res.created) {
                            loop_id++;
                            loops_found++;
                        }
                    } else {
                        for (int iter=0;iter<ic;iter++) { 
                            for (int j=0;j<s;j++) stage.steps.push_back(data[is+j]);
                        }
                    }
                    i += ic * s;
                } else {
                    stage.push_object(data[i]);
                    i++;
                }
                if ((uint64_t)i >= next_report) {
                    sv.update_job_progress((s - 1) * 100 + 100ull * i / n);
                    next_report = i + n / 100 + 1;
                }
            }
        }
        std::vector<BCObjectId>().swap(flat);
        int prev_idx = 0;
        for (auto& step : stage.steps) {
            if (auto* id = std::get_if<BCObjectId>(&step)) {
                if (id->type() == BCObjectType::Loop) {
                    while (id->index() < loop_id && prev_idx < t.steps.size()) {
                        if (auto* li = std::get_if<BCLoopInstance>(&t.steps[prev_idx])) {
                            if (li->full_id() == *id) {
                                step = BCLoopInstance{ id->index(), li->iterations };
                                prev_idx++;
                                break;
                            }
                        }
                        prev_idx++;
                    }
                }
            }
        }
        t = std::move(stage);
        // printf("Size %d: Found %d loops with %d usages and %d total iterations (vec size %zu)\n",
        //     s, loops_found, instances_found, total_its, t.steps.size());
    }
    sv.update_job_progress(MAX_LOOP_SIZE * 100);
    printf("Found %zu loops and compressed down to %zu lines of trace\n", db.store.loops().size(), t.size());
    return t;
}

namespace {

// A program can map a system library from disk itself, bypassing the loader (and any hooks
// in the copy that is already loaded): NtOpenSection on \KnownDlls\ntdll.dll, then
// NtMapViewOfSection on Windows. open then mmap at offset 0 on Linux and Mac
class MappedImageTracker {
public:
    // far from the ones the tracer hands out
    static constexpr uint32_t FIRST_ID = 0x10000;

    void observe(BCObjectStore& store, const std::string& call,
            const std::vector<BCSyscallArg>& args, const std::vector<BCSyscallMem>& mems) {

        switch (str_cth(call.c_str())) {
            STRCASE("NtOpenSection"):
            STRCASE("NtOpenFile"):
            STRCASE("NtCreateFile"):
                remember(out_value(mems, 0), path_in(mems));
                break;

            STRCASE("NtCreateSection"): {
                auto file = paths.find(arg_value(args, 6));
                if (file != paths.end()) remember(out_value(mems, 0), file->second);
                break;
            }

            STRCASE("NtClose"):
            STRCASE("close"):
                paths.erase(arg_value(args, 0));
                break;

            STRCASE("NtMapViewOfSection"):
                map_view(store, args, mems);
                break;

            STRCASE("open"):
            STRCASE("openat"):
            STRCASE("openat2"):
            STRCASE("creat"):
                if (!failed(args)) remember(result(args), path_in(mems));
                break;

            STRCASE("dup"):
            STRCASE("dup2"):
            STRCASE("dup3"): {
                auto file = paths.find(arg_value(args, 0));
                if (file == paths.end() || failed(args)) break;
                // dup returns the new descriptor, dup2/dup3 take it as the second argument
                const bool has_target = call != "dup";
                remember(has_target ? arg_value(args, 1) : result(args), file->second);
                break;
            }

            STRCASE("mmap"):
            STRCASE("mmap2"):
                map_file(store, args);
                break;
            }
    }

private:
    std::unordered_map<uint64_t, std::string> paths;    // handle -> NT path
    uint32_t next_id = FIRST_ID;

    void remember(uint64_t handle, const std::string& path) {
        if (handle && !path.empty()) paths[handle] = path;
    }

    static uint64_t result(const std::vector<BCSyscallArg>& args) {
        for (const BCSyscallArg& a : args) if (a.ordinal == -1) return a.value_post;
        return 0;
    }

    // Linux reports errors as -errno in the return value
    static bool failed(const std::vector<BCSyscallArg>& args) {
        const uint64_t r = result(args);
        return r >= (uint64_t)-4096 || (r >= 0xFFFFF000ull && r <= 0xFFFFFFFFull);
    }

    static uint64_t arg_value(const std::vector<BCSyscallArg>& args, int ordinal) {
        for (const BCSyscallArg& a : args) if (a.ordinal == ordinal) return a.value_pre;
        return 0;
    }

    // What the kernel wrote through an argument (a handle, a base address or a size)
    static uint64_t out_value(const std::vector<BCSyscallMem>& mems, int ordinal) {
        for (const BCSyscallMem& m : mems) {
            if (m.pre || m.ordinal != ordinal || m.data.empty() || m.data.size() > 8) continue;
            
            uint64_t value = 0;
            for (size_t i = m.data.size(); i-- > 0;) value = (value << 8) | m.data[i];
            return value;
        }

        return 0;
    }

    static std::string path_in(const std::vector<BCSyscallMem>& mems) {
        for (const BCSyscallMem& m : mems) {
            if (!m.pre) continue;

            if (m.type == BC_MEM_STRING) {
                std::string narrow(m.data.begin(), m.data.end());
                narrow.resize(strnlen(narrow.c_str(), narrow.size()));
                return narrow;
            }

            if (m.type != BC_MEM_WSTRING) continue;

            std::string path;
            for (size_t i = 0; i + 1 < m.data.size(); i += 2) {
                const uint16_t c = (uint16_t)(m.data[i] | (m.data[i + 1] << 8));
                if (!c) break;

                path += c < 0x80 ? (char)c : '?';
            }

            return path;
        }

        return {};
    }

    static std::string lower(std::string s) {
        for (char& c : s) c = (char)std::tolower((unsigned char)c);
        return s;
    }

    void map_view(BCObjectStore& store, const std::vector<BCSyscallArg>& args, const std::vector<BCSyscallMem>& mems) {

        if ((arg_value(args, 1) & 0xFFFFFFFFull) != 0xFFFFFFFFull) return;

        for (const BCSyscallArg& a : args) {
            if (a.ordinal == -1 && (int32_t)a.value_post < 0) return;
        }

        auto section = paths.find(arg_value(args, 0));
        const uint64_t base = out_value(mems, 2);
        const uint64_t size = out_value(mems, 6);
        if (section == paths.end() || !base || !size) return;

        adopt(store, section->second, base, size);
    }

    // mmap(addr, length, prot, flags, fd, offset)
    void map_file(BCObjectStore& store, const std::vector<BCSyscallArg>& args) {

        if (failed(args) || arg_value(args, 5) != 0) return;

        auto file = paths.find(arg_value(args, 4) & 0xFFFFFFFFull);
        const uint64_t base = result(args);
        const uint64_t size = arg_value(args, 1);
        if (file == paths.end() || !base || !size) return;

        adopt(store, file->second, base, size);
    }

    // Registers [base, base + size) as a second copy of the module the path names
    void adopt(BCObjectStore& store, const std::string& path, uint64_t base, uint64_t size) {

        const size_t slash = path.find_last_of("\\/");
        const std::string name = lower(slash == std::string::npos ? path : path.substr(slash + 1));

        const BCModule* twin = nullptr;
        for (const auto& m : store.modules()) {
            if (m->start == base || lower(m->name) != name) continue;

            const bool same_size = ((m->end - m->start + 0xFFF) & ~0xFFFull) == ((size + 0xFFF) & ~0xFFFull);
            if (!twin || same_size) twin = m.get();
            if (same_size) break;
        }

        if (!twin) return;

        if (store.get_module_by_addr(base) || store.get_module_by_addr(base + size - 1)) return;

        store.insert_module(next_id++, base, base + size, twin->name + " (mapped)", twin->path, twin);
        printf("[MODULE] %s mapped by the program at %llX-%llX\n", twin->name.c_str(),
            (unsigned long long)base, (unsigned long long)(base + size));
    }
};

}

// Puts the steps of each thread together, threads in the order they appear in
static void group_by_thread(std::vector<BCObjectId>& steps,
        const std::vector<std::pair<thread_counter_t, size_t>>& runs, std::vector<BCThreadSpan>& threads) {

    std::unordered_map<thread_counter_t, size_t> index;
    std::vector<size_t> lengths;
    std::vector<thread_counter_t> ids;

    for (const auto& [thread, length] : runs) {
        auto [it, fresh] = index.insert({ thread, ids.size() });
        if (fresh) {
            ids.push_back(thread);
            lengths.push_back(0);
        }
        lengths[it->second] += length;
    }

    std::vector<size_t> at(ids.size());
    for (size_t k = 0, begin = 0; k < ids.size(); begin += lengths[k++]) {
        threads.push_back({ ids[k], begin });
        at[k] = begin;
    }

    if (ids.size() < 2) return;

    std::vector<BCObjectId> grouped(steps.size());
    size_t from = 0;
    for (const auto& [thread, length] : runs) {
        size_t& to = at[index[thread]];
        std::copy(steps.begin() + from, steps.begin() + from + length, grouped.begin() + to);
        from += length;
        to += length;
    }

    steps.swap(grouped);
}

BCDatabase load_database(const std::string& path, BCStatusViewModel& sv) {

    std::vector<BCObjectId> raw_data;
    std::ifstream f(path, std::ios::binary);

    f.seekg(0, std::ios::end);
    uint64_t fsize = f.tellg();
    f.seekg(0, std::ios::beg);

    Header hdr; f.read(reinterpret_cast<char*>(&hdr), sizeof(Header));

    BCDatabase db;
    db.crc_hash = hdr.hash;
    db.x64 = hdr.arch != 0;
    MappedImageTracker mapped_images;

    uint64_t total_size = fsize - (uint64_t)f.tellg();
    std::vector<char> buffer(total_size);
    f.read(buffer.data(), buffer.size());

    const char* ptr = buffer.data();
    const char* end = ptr + buffer.size();

    const size_t record_size = hdr.version < 4 ? sizeof(bc_block_trace_legacy_t)
        : hdr.arch ? sizeof(bc_block_trace_x64_t) : sizeof(bc_block_trace_x86_t);

    const bool compressed = hdr.version >= 4 && hdr.flags != BC_FLAGS_UNSET && (hdr.flags & BC_FLAG_COMPRESSED);

    uint64_t trace_length = buffer.size() / record_size; // Warning: rough
    raw_data.reserve(trace_length);
    // The record count of a compressed trace isn't known, so show thousandths of the file
    sv.setup_job("Loading trace", compressed ? 1000 : trace_length);
    std::vector<char> inflated;

    int prog = 0;
    int full_chunks = 0;

    struct PendingSyscall {
        std::vector<BCSyscallArg> args;
        std::vector<BCSyscallMem> mems;
    };
    std::unordered_map<thread_counter_t, PendingSyscall> pending_calls;

    std::vector<std::pair<thread_counter_t, size_t>> runs;
    thread_counter_t bbl_thread = 0;
    auto add_step = [&](BCObjectId id, thread_counter_t thread) {
        raw_data.push_back(id);
        if (runs.empty() || runs.back().first != thread) runs.push_back({ thread, 0 });
        runs.back().second++;
    };

    auto report_progress = [&]() {
        sv.update_job_progress(compressed ? 1000 * (uint64_t)(ptr - buffer.data()) / buffer.size() : prog);
    };

    auto read_syscall = [&](uint32_t& def_id, bc_syscall_gateway_t& gateway, uint8_t& mem_count,
            thread_counter_t& thread, bool& known_thread, int arg_count) {
        size_t size;
        mem_count = 0;
        thread = 0;

        known_thread = hdr.version >= 6 || (hdr.version == 5 && arg_count > 0);
        if (hdr.version == 2) {
            const uint32_t* v2 = reinterpret_cast<const uint32_t*>(ptr); // sysnum, gateway
            def_id = v2[0];
            gateway = static_cast<bc_syscall_gateway_t>(v2[1]);
            size = 2 * sizeof(uint32_t);

        } else if (hdr.version >= 6) {
            const bc_syscall_trace_t* sct = reinterpret_cast<const bc_syscall_trace_t*>(ptr);
            def_id = sct->def_id;
            gateway = static_cast<bc_syscall_gateway_t>(sct->gateway);
            mem_count = sct->mem_count;
            thread = sct->thread_id;

            size = sizeof(bc_syscall_trace_t);

        } else {
            const bc_syscall_trace_v5_t* sct = reinterpret_cast<const bc_syscall_trace_v5_t*>(ptr);
            def_id = sct->def_id;
            gateway = static_cast<bc_syscall_gateway_t>(sct->gateway);

            if (hdr.version >= 5) mem_count = sct->mem_count; // padding before that
            
            size = sizeof(bc_syscall_trace_v5_t);
            if (hdr.version >= 5 && arg_count > 0)
                thread = reinterpret_cast<const bc_syscall_arg_legacy_t*>(ptr + size)->thread_id;
        }

        ptr += size;
        prog += size / record_size;
    };

    struct SyscallArgRecord { uint64_t value; int8_t ordinal; uint8_t size; bc_syscall_arg_mode_t mode; };

    auto read_syscall_arg = [&]() {
        SyscallArgRecord r;
        if (hdr.version >= 6) {
            const bc_syscall_arg_t* a = reinterpret_cast<const bc_syscall_arg_t*>(ptr);
            r = { a->value, a->ordinal, a->size, a->mode };
            ptr += sizeof(bc_syscall_arg_t);
            prog += sizeof(bc_syscall_arg_t) / record_size;
        } else {
            const bc_syscall_arg_legacy_t* a = reinterpret_cast<const bc_syscall_arg_legacy_t*>(ptr);
            r = { a->value, a->ordinal, a->size, a->mode };
            ptr += sizeof(bc_syscall_arg_legacy_t);
            prog += sizeof(bc_syscall_arg_legacy_t) / record_size;
        }
        return r;
    };

    // Reads the variable-length memory records that follow a syscall's args
    auto read_syscall_mems = [&](uint8_t count, bool pre, std::vector<BCSyscallMem>& out) {
        while (count--) {
            const bc_syscall_mem_t* m = reinterpret_cast<const bc_syscall_mem_t*>(ptr);
            if (sizeof(bc_syscall_mem_t) > (size_t)(end - ptr)
                || sizeof(bc_syscall_mem_t) + m->captured > (size_t)(end - ptr)) {
                sv.show_error("The trace has a truncated syscall memory record, loading stopped there");
                ptr = end;
                return;
            }

            BCSyscallMem mem;
            mem.addr    = m->addr;
            mem.size    = m->size;
            mem.data.assign(m->data, m->data + m->captured);
            mem.ordinal = m->ordinal;
            mem.pre     = pre;
            mem.mode    = static_cast<bc_syscall_arg_mode_t>(m->mode);
            mem.type    = static_cast<bc_syscall_mem_type_t>(m->type);
            out.push_back(std::move(mem));

            size_t size = sizeof(bc_syscall_mem_t) + m->captured;
            ptr += size;
            prog += size / record_size;
        }
    };

    // bool enrique = false;
    while (ptr < end) {

        bc_trace_event_header_t eh = *reinterpret_cast<const bc_trace_event_header_t*>(ptr);
        ptr += sizeof(bc_trace_event_header_t);

        switch (eh.type) {
            
            case EV_BBL: {
                if (eh.count && eh.count != hdr.chunk_size) printf("[BBL] x%d (partial flush)\n\n", eh.count);
                else full_chunks++;
                if (hdr.version >= 4) {
                    memcpy(&bbl_thread, ptr, sizeof(bbl_thread));
                    ptr += sizeof(thread_counter_t);
                }

                const char* records = ptr;
                if (compressed) {
                    uint32_t size;
                    memcpy(&size, ptr, sizeof(size));
                    ptr += sizeof(size);

                    inflated.resize((size_t)eh.count * record_size);
                    uLongf length = (uLongf)inflated.size();

                    if (size > (size_t)(end - ptr)
                        || uncompress((Bytef*)inflated.data(), &length, (const Bytef*)ptr, size) != Z_OK
                        || length != inflated.size()) {
                        sv.show_error("The trace has a corrupted or truncated chunk, loading stopped there");
                        ptr = end;
                        break;
                    }

                    ptr += size;
                    records = inflated.data();
                }

                while (eh.count--) {
                    BCAddr addr;
                    if (record_size == sizeof(bc_block_trace_x86_t)) {
                        addr = reinterpret_cast<const bc_block_trace_x86_t*>(records)->pc;
                    } else {
                        // The version 3 record starts with the same two fields
                        const bc_block_trace_x64_t* bb = reinterpret_cast<const bc_block_trace_x64_t*>(records);
                        addr = (BCAddr)bb->pc_low | ((BCAddr)bb->pc_mid << 32);
                    }
                    // if (!(addr % 100000 == 0 || addr % 0x100000 == 0)) {
                    //     printf("0x%8tX: Freaky addr %16zX\n", ptr-buffer.data(), addr);
                    //     enrique = true;
                    // }
                    if (hdr.version < 4) bbl_thread = reinterpret_cast<const bc_block_trace_legacy_t*>(records)->thread_id;

                    BCInsertionResult r = db.store.insert_basic_block("", addr);
                    add_step(r.id, bbl_thread);
                    records += record_size;

                    if (!compressed) sv.update_job_progress(prog++);
                }

                if (compressed) report_progress();
                else ptr = records;
                break;
            }

            case EV_SYSCALL_BEGIN: {
                uint32_t def_id; bc_syscall_gateway_t gateway; uint8_t mem_count; thread_counter_t thread; bool known_thread;
                read_syscall(def_id, gateway, mem_count, thread, known_thread, eh.count);

                if (eh.count == 0) {
                    pending_calls.erase(thread);    // nothing left over from an unfinished call
                    report_progress();
                    break;
                }

                PendingSyscall& pending = pending_calls[thread];
                pending.args.clear();
                pending.mems.clear();

                for (int i=0;i<eh.count;i++) {
                    const SyscallArgRecord a = read_syscall_arg();

                    BCSyscallArg sa;
                    sa.ordinal    = a.ordinal;
                    sa.value_pre  = a.value;
                    sa.value_post = a.value;
                    sa.mode       = a.mode;
                    sa.size       = a.size;

                    pending.args.push_back(sa);
                }

                read_syscall_mems(mem_count, true, pending.mems);

                report_progress();
                break;
            }
            
            case EV_SYSCALL_END: {
                uint32_t def_id; bc_syscall_gateway_t gateway; uint8_t mem_count; thread_counter_t thread; bool known_thread;
                read_syscall(def_id, gateway, mem_count, thread, known_thread, eh.count);

                PendingSyscall pending;
                {
                    auto it = pending_calls.find(thread);
                    if (it != pending_calls.end()) {
                        pending = std::move(it->second);
                        pending_calls.erase(it);
                    }
                }
                std::vector<BCSyscallArg>& pca = pending.args;

                for (int i=0;i<eh.count;i++) {
                    const SyscallArgRecord a = read_syscall_arg();

                    if (a.ordinal == -1) pca.push_back(BCSyscallArg { 0, a.value, -1, a.size, a.mode });
                    else for (BCSyscallArg& pa : pca) {
                        if (a.ordinal == pa.ordinal) {
                            pa.value_post = a.value;
                            break;
                        }
                    }

                    
                }

                read_syscall_mems(mem_count, false, pending.mems);

                mapped_images.observe(db.store, db.store.get_or_create_def(def_id).name, pca, pending.mems);

                BCInsertionResult r = db.store.insert_syscall_instance(def_id, gateway, pca, std::move(pending.mems));
                // printf("After syscall insert: modules_.size()=%zu first_module_start=0x%lx\n",
                    // db.store.modules().size(),
                    // db.store.modules().empty() ? 0 : db.store.modules()[0]->start);
                add_step(r.id, known_thread ? thread : bbl_thread);

                report_progress();
                break;
            }

            case EV_MODULE: {
                const bc_module_trace_t* mod = reinterpret_cast<const bc_module_trace_t*>(ptr);
                ptr += offsetof(bc_module_trace_t, strings);

                std::string name = ptr;
                ptr += name.size() + 1;

                std::string path = ptr;
                ptr += path.size() + 1;

                printf("[MODULE #%d] Name: %s\nStart: %lX\nEnd: %lX\n", mod->module_id, name.c_str(), mod->start, mod->end);
                printf("Path: %s\n\n", path.c_str());

                BCInsertionResult r = db.store.insert_module(mod->module_id, mod->start, mod->end, name, path);

                int total_size = sizeof(bc_module_trace_t) + mod->strings_size;

                prog += (total_size / record_size);
                report_progress();

                break;
            }

            case EV_SYSCALL_DEF: {
                const bc_syscall_def_t* def = reinterpret_cast<const bc_syscall_def_t*>(ptr);
                db.store.insert_syscall_def(def->def_id, def->sysnum, std::string(ptr + offsetof(bc_syscall_def_t, name)));
                
                ptr += offsetof(bc_syscall_def_t, name) + def->name_size;
                break;
            }

            case EV_EXCEPTION: {
                bc_exception_trace_t info;
                if (sizeof(info) > (size_t)(end - ptr)) {
                    sv.show_error("The trace has a truncated exception record, loading stopped there");
                    ptr = end;
                    break;
                }

                memcpy(&info, ptr, sizeof(info));
                ptr += sizeof(info);
                prog += sizeof(info) / record_size;

                add_step(db.store.insert_exception(info).id, info.thread_id);

                report_progress();
                break;
            }

            default: {
                char msg[96];
                snprintf(msg, sizeof(msg), "Unrecognized event type %X at 0x%zx, loading stopped there",
                    eh.type, (size_t)(ptr - buffer.data()) + sizeof(Header) - sizeof(eh));
                sv.show_error(msg);
                ptr = end;
            }
        }

        if (eh.type != EV_BBL && full_chunks > 0) {
            printf("[BBL] x%d (%dx full flush)\n\n", full_chunks*hdr.chunk_size, full_chunks);
            full_chunks = 0;
        }

    }

    std::vector<char>().swap(buffer);
    std::vector<char>().swap(inflated);

    printf("Architecture: %s \nHash: %X \n", (hdr.arch ? "x64" : "x86"), db.crc_hash);
    printf("Loaded %zu basic blocks and %zu trace steps\n", db.store.basic_blocks().size(), raw_data.size());

    std::vector<BCThreadSpan> threads;
    group_by_thread(raw_data, runs, threads);
    printf("Threads: %zu\n", threads.size());

    // Each stage takes over the previous one's trace, so that only one copy stays in memory
    BCTrace t1 = build_chains(db, std::move(raw_data), threads, sv);
    BCTrace t2 = deloop(db, std::move(t1), sv);
    // BCTrace t3 = inflate(db, build_chains(db, flatten(t2, false), sv), t2, sv);

    db.apply_trace(std::move(t2));
    db.apply_prevs_nexts(sv);
    db.find_hot_cold_blocks(sv);

    return db;
}
