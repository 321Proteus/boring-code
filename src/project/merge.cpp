#include "project/merge.hpp"
#include "binary/direct.hpp"
#include "loader/loader.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <zlib.h>

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// What an object runs, as basic blocks, syscalls and exceptions only
void expand(const BCDatabase& db, BCObjectId id, uint64_t iterations, std::vector<BCObjectId>& out) {
    switch (id.type()) {
        case BCObjectType::Loop: {
            const BCLoop* loop = db.store.get_loop(id);
            for (uint64_t i = 0; i < iterations; i++)
                for (size_t j = 0; j < loop->raw_body.size(); j++)
                    expand(db, loop->raw_body[j], loop->body_iterations[j], out);
            break;
        }
        case BCObjectType::Block:
            for (const BCObject* member : db.store.get_block(id)->members) out.push_back(member->id);
            break;
        default:
            out.push_back(id);
    }
}

// Appends the trace as the plain sequence of what ran, one run of steps per thread
void append_expanded(const BCDatabase& db, const BCTrace& trace, std::vector<BCObjectId>& flat,
        std::vector<BCThreadSpan>& threads) {
    for (size_t span = 0; span < trace.threads.size(); span++) {
        threads.push_back({ trace.threads[span].thread, flat.size() });
        for (size_t i = trace.threads[span].begin; i < trace.span_end(span); i++) {
            const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&trace.steps[i]);
            expand(db, get_id(trace.steps[i]), loop ? loop->iterations : 0, flat);
        }
    }
}

} // namespace

BCImportStats import_trace(BCProject& project, const std::string& path, BCStatusViewModel& sv) {

    BCProjectImage image = project.read_image(sv);
    BCDatabase& c = *image.database;
    BCProjectContent& content = image.content;

    BCParsedTrace parsed = parse_trace(path, sv);
    BCDatabase& p = parsed.db;
    if (p.x64 != c.x64) throw std::runtime_error("This trace is of another executable than the project's");
    if (parsed.steps.empty()) throw std::runtime_error("The trace has no steps");

    BCModuleFiles files;
    resolve_modules(path, p, sv, &files);   // the providers are not needed

    // Files are the same when their images are, see image_crc. Those of the project are read when first asked for
    std::map<int64_t, std::optional<uint32_t>> project_images;
    auto project_image = [&](int64_t id) -> std::optional<uint32_t> {
        auto known = project_images.find(id);
        if (known != project_images.end()) return known->second;
        std::optional<uint32_t> crc;
        if (const std::shared_ptr<MappedFile> file = open_image_file(content.files.at(id))) crc = image_crc(*file);
        project_images[id] = crc;
        return crc;
    };

    // The program: the same file, or one that loads the same image (another signature, overlay, symbols...)
    if (p.crc_hash != c.crc_hash) {
        const BCModule* main = nullptr;
        for (const auto& m : p.store.modules()) if (!main || m->index < main->index) main = m.get();
        auto main_file = main ? files.find(main->file_index) : files.end();
        const bool same = main_file != files.end() && !content.files.empty()
            && project_image(content.files.begin()->first) == image_crc(*main_file->second);
        if (!same) throw std::runtime_error("This trace is of another executable than the project's");
    }

    BCImportStats stats;
    BCImageTrace fresh;
    fresh.name = std::filesystem::u8path(path).filename().u8string();
    fresh.source = fingerprint_of(path);

    // Modules: the same file is the same module whatever its address was. A file mapped twice has a module for each
    std::map<int64_t, std::vector<int64_t>> modules_of_file;
    int64_t next_module = 0;
    {
        std::set<int64_t> seen;
        for (const BCImageTrace& t : content.traces)
            for (const BCImageMapping& m : t.mappings) {
                if (seen.insert(m.module).second) modules_of_file[m.file].push_back(m.module);
                next_module = std::max(next_module, m.module + 1);
            }
        for (auto& [file, ids] : modules_of_file) std::sort(ids.begin(), ids.end());
    }

    std::map<uint32_t, std::vector<const BCModule*>> mappings_of_file;      // in the new trace
    for (const auto& m : p.store.modules()) mappings_of_file[m->file_index].push_back(m.get());

    std::map<uint32_t, int64_t> module_ids;     // new trace -> project
    for (auto& [file_index, mappings] : mappings_of_file) {
        std::sort(mappings.begin(), mappings.end(), [](const BCModule* a, const BCModule* b) { return a->index < b->index; });
        const BCModule& first = *mappings[0];

        auto found = files.find(file_index);
        const bool has_crc = found != files.end();
        const uint32_t crc = has_crc ? (uint32_t)crc32(crc32(0L, Z_NULL, 0), found->second->data(), (uInt)found->second->size()) : 0;

        int64_t file_id = -1;
        for (const auto& [id, f] : content.files) {
            if (has_crc && f.has_crc && f.crc == crc) {
                file_id = id;
                break;
            }
        }

        // Another file with the same image, such as the program with another signature or stripped
        if (file_id < 0 && has_crc) {
            const uint32_t image = image_crc(*found->second);
            for (const auto& [id, f] : content.files) {
                if (f.has_crc && project_image(id) == image) {
                    file_id = id;
                    stats.files_same_image++;
                    break;
                }
            }
        }

        // A file that was missing in one of the traces is the one of the same name that is not
        if (file_id < 0) {
            for (const auto& [id, f] : content.files) {
                if ((f.has_crc && has_crc) || lower(f.name) != lower(first.name)) continue;
                
                if (file_id < 0 || lower(f.path) == lower(first.path)) file_id = id;
            }
            if (file_id >= 0 && has_crc && !content.files[file_id].has_crc) {
                content.files[file_id] = make_image_file(first, found->second.get(), false);
                if (content.files[file_id].data.empty()) stats.files_referenced++;
            }
        }

        for (size_t k = 0; k < mappings.size(); k++) {
            const BCModule& m = *mappings[k];

            int64_t id;
            if (file_id >= 0 && k < modules_of_file[file_id].size()) {
                id = modules_of_file[file_id][k];
            } else {
                id = next_module++;
                if (file_id < 0) {
                    file_id = id;       // the first mapping gives the file its id
                    content.files[file_id] = make_image_file(first, has_crc ? found->second.get() : nullptr, false);
                    if (has_crc && content.files[file_id].data.empty()) stats.files_referenced++;
                }
                modules_of_file[file_id].push_back(id);

                const BCModule* original = k ? c.store.get_module_by_addr(canonical_start(file_id)) : nullptr;
                c.store.insert_module((uint32_t)id, canonical_start(id), canonical_start(id) + std::max<uint64_t>(m.end - m.start, 1),
                    m.name, m.path, original);
            }

            module_ids[m.index] = id;
            fresh.mappings.push_back({ id, file_id, m.start, m.end, m.name, m.path });

            // A module that was smaller before has to reach as far as the code of this one
            BCModule* known = c.store.get_module_by_addr(canonical_start(id));
            if (known) known->end = std::max<BCAddr>(known->end, known->start + (m.end - m.start));
        }
    }

    // Code, syscalls and exceptions of the new trace, as objects of the project
    std::vector<BCObjectId> translated;
    {
        std::vector<BCObjectId> bb_map(p.store.basic_blocks().size());
        for (const auto& b : p.store.basic_blocks()) {
            const BCModule* module = p.store.get_module_by_addr(b->address);
            const BCAddr address = module ? canonical_start(module_ids.at(module->index)) + (b->address - module->start) : b->address;

            const BCInsertionResult r = c.store.insert_basic_block("", address);
            bb_map[b->id.index()] = r.id;
            if (!r.created) stats.basic_blocks_shared++;
        }
        stats.basic_blocks = bb_map.size();

        std::map<uint32_t, uint32_t> def_map;
        uint32_t next_def = 0;
        for (const auto& [id, def] : c.store.syscall_defs()) next_def = std::max(next_def, id + 1);
        for (const auto& [id, def] : p.store.syscall_defs()) {
            uint32_t known = next_def;
            for (const auto& [other_id, other] : c.store.syscall_defs())
                if (other.sysnum == def.sysnum && other.name == def.name) known = other_id;
            if (known == next_def) c.store.insert_syscall_def(next_def++, def.sysnum, def.name);
            def_map[id] = known;
        }

        std::vector<BCObjectId> syscall_map, exception_map;
        for (const auto& s : p.store.syscalls())
            syscall_map.push_back(c.store.insert_syscall_instance(def_map.at(s->def_id), s->gateway, s->args, s->mems).id);
        for (const auto& e : p.store.exceptions()) exception_map.push_back(c.store.insert_exception(e->info).id);
        stats.syscalls = syscall_map.size();
        stats.exceptions = exception_map.size();

        translated.reserve(parsed.steps.size());
        for (const BCObjectId id : parsed.steps) {
            switch (id.type()) {
                case BCObjectType::BasicBlock: translated.push_back(bb_map[id.index()]); break;
                case BCObjectType::Syscall:    translated.push_back(syscall_map[id.index()]); break;
                default:                       translated.push_back(exception_map[id.index()]); break;
            }
        }
        std::vector<BCObjectId>().swap(parsed.steps);
    }

    // What constantly follows what, over all traces. New traces can only take such links away
    BCGlue glue;
    {
        std::vector<BCObjectId> all;
        std::vector<BCThreadSpan> threads;
        for (const BCImageTrace& t : content.traces) append_expanded(c, t.trace, all, threads);
        for (const BCThreadSpan& span : parsed.threads) threads.push_back({ span.thread, all.size() + span.begin });
        all.insert(all.end(), translated.begin(), translated.end());

        glue = find_glue(c, all, threads, sv);
    }

    std::set<std::string> taken;
    for (const auto& [id, name] : c.user_names) taken.insert(name);

    // Blocks the links no longer hold together are split. The first piece keeps the block, the others are new
    const size_t old_blocks = c.store.blocks().size();
    std::vector<bool> dissolved(old_blocks);
    std::unordered_map<BCObjectId, std::vector<BCObjectId>> pieces_of;
    std::unordered_set<BCObjectId> old_members;

    for (size_t index = 0; index < old_blocks; index++) {
        BCBlock& block = *c.store.blocks()[index];
        const std::vector<BCObject*> members = block.members;
        for (const BCObject* m : members) old_members.insert(m->id);

        std::vector<std::vector<BCObject*>> runs { { members[0] } };
        for (size_t i = 1; i < members.size(); i++) {
            auto next = glue.find(members[i - 1]->id);
            if (next != glue.end() && next->second == members[i]->id) runs.back().push_back(members[i]);
            else runs.push_back({ members[i] });
        }
        if (runs.size() == 1) continue;

        stats.blocks_split++;
        auto renamed = c.user_names.find(block.id);
        const std::string base = renamed != c.user_names.end() ? renamed->second : block.name;
        std::vector<BCObjectId> pieces;
        bool kept = false;
        int number = 0;
        for (const auto& run : runs) {
            if (run.size() == 1) {
                pieces.push_back(run[0]->id);
            } else if (!kept) {
                block.members = run;
                pieces.push_back(block.id);
                kept = true;
            } else {
                std::string name;
                do name = base + "_b" + std::to_string(++number); while (c.store.get_by_name(name) || taken.count(name));
                const BCObjectId id = c.store.insert_block(name, run).id;
                c.user_names[id] = name;
                taken.insert(name);
                pieces.push_back(id);
            }
        }
        if (!kept) dissolved[index] = true;     // nothing of it is left but single blocks
        pieces_of[block.id] = std::move(pieces);
    }

    // Chains of code no trace had before
    {
        std::unordered_set<BCObjectId> has_incoming;
        for (const auto& [src, dst] : glue) has_incoming.insert(dst);

        for (const auto& [src, dst] : glue) {
            if (has_incoming.count(src) || old_members.count(src)) continue;

            std::vector<BCObject*> members;
            for (BCObjectId curr = src;; curr = glue.at(curr)) {
                members.push_back(c.store.get(curr));
                if (!glue.count(curr)) break;
            }
            c.store.insert_block("", members);
            stats.blocks_new++;
        }
    }

    // Loops and older traces that went through a split block go through its pieces
    if (!pieces_of.empty()) {
        for (const auto& loop : c.store.loops()) {
            std::vector<BCStep> body;
            bool changed = false;
            for (size_t i = 0; i < loop->raw_body.size(); i++) {
                auto split = pieces_of.find(loop->raw_body[i]);
                if (split == pieces_of.end()) {
                    body.push_back({ loop->raw_body[i], loop->body_iterations[i] });
                } else {
                    for (const BCObjectId piece : split->second) body.push_back({ piece, 0 });
                    changed = true;
                }
            }
            if (changed) c.store.replace_loop_body(*loop, body);
        }

        for (BCImageTrace& t : content.traces) {
            BCTrace updated;
            for (size_t span = 0; span < t.trace.threads.size(); span++) {
                updated.threads.push_back({ t.trace.threads[span].thread, updated.size() });
                for (size_t i = t.trace.threads[span].begin; i < t.trace.span_end(span); i++) {
                    const BCObjectId* id = std::get_if<BCObjectId>(&t.trace.steps[i]);
                    auto split = id ? pieces_of.find(*id) : pieces_of.end();
                    if (split == pieces_of.end()) updated.steps.push_back(t.trace.steps[i]);
                    else for (const BCObjectId piece : split->second) updated.push_object(piece);
                }
            }
            t.trace = std::move(updated);
        }
    }

    // The new trace, in blocks and then in loops
    BCTrace blocked;
    {
        std::unordered_map<BCObjectId, const BCBlock*> block_at;
        for (size_t index = 0; index < c.store.blocks().size(); index++) {
            if (index < old_blocks && dissolved[index]) continue;
            const BCBlock& block = *c.store.blocks()[index];
            block_at[block.members[0]->id] = &block;
        }

        blocked.steps.reserve(translated.size());
        size_t span = 0;
        for (size_t i = 0; i < translated.size();) {
            if (span < parsed.threads.size() && i == parsed.threads[span].begin) {
                blocked.threads.push_back({ parsed.threads[span].thread, blocked.size() });
                span++;
            }
            const size_t end = span < parsed.threads.size() ? parsed.threads[span].begin : translated.size();

            auto block = block_at.find(translated[i]);
            bool whole = false;
            if (block != block_at.end() && i + block->second->members.size() <= end) {
                whole = true;
                for (size_t k = 0; k < block->second->members.size(); k++)
                    if (block->second->members[k]->id != translated[i + k]) { whole = false; break; }
            }

            if (whole) {
                blocked.push_object(block->second->id);
                i += block->second->members.size();
            } else {
                blocked.push_object(translated[i]);
                i++;
            }
        }
    }
    std::vector<BCObjectId>().swap(translated);

    const size_t old_loops = c.store.loops().size();
    fresh.trace = deloop(c, std::move(blocked), sv);

    stats.loops_new = c.store.loops().size() - old_loops;
    {
        std::unordered_set<BCObjectId> blocks_used, loops_used;
        for (const BCTraceStep& step : fresh.trace.steps) {
            const BCObjectId id = get_id(step);
            if (id.type() == BCObjectType::Block) blocks_used.insert(id);
            else if (id.type() == BCObjectType::Loop) loops_used.insert(id);
        }
        stats.blocks = blocks_used.size();
        stats.loops = loops_used.size();
        for (const BCObjectId id : blocks_used) if (id.index() < old_blocks) stats.blocks_shared++;
        for (const BCObjectId id : loops_used) if (id.index() < old_loops) stats.loops_shared++;
    }

    content.traces.push_back(std::move(fresh));
    sv.setup_job("Saving the project", 1000);
    project.replace(c, content, [&sv](uint64_t done) { sv.update_job_progress(done); });
    stats.trace_id = project.traces().back().first;
    return stats;
}

std::string verify_trace(const BCDatabase& shown, const std::string& path, BCStatusViewModel& sv) {

    std::vector<BCObjectId> mine;
    std::vector<BCThreadSpan> my_threads;
    append_expanded(shown, shown.trace, mine, my_threads);

    BCParsedTrace parsed = parse_trace(path, sv);
    const BCDatabase& file = parsed.db;

    if (my_threads.size() != parsed.threads.size()) return "Thread counts differ";
    if (mine.size() != parsed.steps.size())
        return "The project runs " + std::to_string(mine.size()) + " steps, the file " + std::to_string(parsed.steps.size());

    for (size_t k = 0; k < my_threads.size(); k++)
        if (my_threads[k].thread != parsed.threads[k].thread || my_threads[k].begin != parsed.threads[k].begin)
            return "Thread " + std::to_string(k) + " differs";

    for (size_t i = 0; i < mine.size(); i++) {
        const BCObjectId a = mine[i], b = parsed.steps[i];
        bool same = a.type() == b.type();
        if (same && a.type() == BCObjectType::BasicBlock) {
            same = shown.store.get_bbl(a)->address == file.store.get_bbl(b)->address;
        } else if (same && a.type() == BCObjectType::Syscall) {
            const BCSyscall* x = shown.store.get_syscall_instance(a);
            const BCSyscall* y = file.store.get_syscall_instance(b);
            same = x->sysnum == y->sysnum && x->gateway == y->gateway && x->args.size() == y->args.size() && x->mems.size() == y->mems.size();
            for (size_t j = 0; same && j < x->args.size(); j++)
                same = x->args[j].value_pre == y->args[j].value_pre && x->args[j].value_post == y->args[j].value_post;
        } else if (same) {
            const bc_exception_trace_t& x = shown.store.get_exception(a)->info;
            const bc_exception_trace_t& y = file.store.get_exception(b)->info;
            same = x.pc == y.pc && x.code == y.code;
        }
        if (!same) return "Step " + std::to_string(i) + " differs";
    }

    return {};
}
