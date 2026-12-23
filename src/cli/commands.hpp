#pragma once

#include "model/database.hpp"
#include <cstddef>
#include <iostream>
#include <any>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include "util/file_type.hpp"
#include "model/object.hpp"
#include "project/session.hpp"
#include "analysis/lookup.hpp"
#include "util/overload.hpp"

struct CommandArgs {
    std::string main_arg;
    std::vector<std::pair<std::string, std::string>> additional_args;
    std::string raw;    // everything after the command name
};

class Command {
public:

    Command() = default;

    virtual int exec(const CommandArgs& args, Session& sess) = 0;
    virtual std::any output() const = 0;

    const std::string helpText;

    virtual ~Command() = default;
};

class LoadTraceCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {

        std::string path = args.main_arg;

        if (path == "") {
            std::cerr << "No path has been provided!" << std::endl;
            return 0x1;
        }

        if (!std::filesystem::exists(path)) {
            std::cerr << "Could not find the requested file!" << std::endl;
            return 0x2;
        }

        if (detect_type(path) != BCFileType::BCTRACE) {
            std::cerr << "The provided file is not a valid BoringCode trace!" << std::endl;
            return 0x7;
        }

        auto sv = sess.status_view;

        sess.load_trace(path);
        sess.set("db_loaded", 1);
        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Load a PIN-generated code execution trace from a given path";

};

class BlockDetailsCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {

        if (!sess.has("db_loaded")) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        BCDatabase* db = sess.database.get();
        std::string name = args.main_arg;
        BCObject* obj = db->store.get_by_name(name);
        if (!obj) {
            std::cerr << "Object not found!" << std::endl;
            return 0x4;
        }
        obj->dispatch_details(*sess.details_view);

        for (const BCAddr address : obj->get_code_addrs()) {
            BCCodeProvider* prov = sess.provider_registry->find(address);
            if (!prov) continue;
            for (const BCInstruction& in : prov->get_bb(address)) {
                const std::string comment = db->comment_at(in.va);
                if (!comment.empty()) std::cout << "Comment at " << to_hex(in.va) << ": " << comment << '\n';
            }
        }

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Display details about a block included in the loaded trace";

};

class AddressCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {

        if (!sess.has("db_loaded")) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        const std::vector<BCAddr> addresses = parse_addresses(args.raw);
        if (addresses.empty()) {
            std::cerr << "No address has been provided!" << std::endl;
            return 0x1;
        }

        const BCAddressIndex index(*sess.database, sess.provider_registry.get());

        for (const BCAddr address : addresses) {
            const std::vector<BCAddressMatch> matches = index.find(address);
            if (matches.empty()) std::cout << to_hex(address) << "\tnot found\n";

            for (const BCAddressMatch& m : matches) {
                std::cout << to_hex(address) << "\tbasic block " << m.bb->name;
                if (m.offset) std::cout << " +0x" << to_hex(m.offset);
                if (m.mid_instruction) std::cout << " (mid-instruction)";
                for (const BCBlock* b : m.blocks) std::cout << '\t' << b->name;
                for (const BCLoop* l : m.loops) std::cout << '\t' << l->name;
                std::cout << '\n';
            }
        }

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Find the basic block, block and loops that addresses belong to";

};

inline std::string trimmed(const std::string& text) {
    const size_t from = text.find_first_not_of(" \t\r");
    if (from == std::string::npos) return {};

    return text.substr(from, text.find_last_not_of(" \t\r") - from + 1);
}

inline std::pair<std::string, std::string> split_first(const std::string& text) {
    const std::string all = trimmed(text);
    const size_t space = all.find_first_of(" \t");
    if (space == std::string::npos) return { all, {} };
    
    return { all.substr(0, space), trimmed(all.substr(space)) };
}

class ProjectCommand : public Command {
public:

    explicit ProjectCommand(bool save) : save(save) {}

    int exec(const CommandArgs& args, Session& sess) override {

        const std::string path = trimmed(args.raw);
        if (path.empty()) {
            std::cerr << "No path has been provided!" << std::endl;
            return 0x1;
        }
        if (save && !sess.database) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        try {
            if (save) sess.save_project(path);
            else sess.open_project(path);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }

        sess.set("db_loaded", 1);
        std::cout << '\n' << (save ? "Saved " : "Opened ") << path << std::endl;
        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Save the loaded trace as a project, or reopen one";

private:
    const bool save;
};

class RenameCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {

        if (!sess.has("db_loaded")) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        const auto [old_name, new_name] = split_first(args.raw);
        BCObject* obj = sess.database->store.get_by_name(old_name);
        if (!obj) {
            std::cerr << "Object not found!" << std::endl;
            return 0x4;
        }

        try {
            if (!sess.rename(obj->id, new_name)) {
                std::cerr << "The new name is empty or already taken!" << std::endl;
                return 0x9;
            }
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Rename an object: rename <name> <new name>";

};

class CommentCommand : public Command {
public:

    explicit CommentCommand(bool remove) : remove(remove) {}

    int exec(const CommandArgs& args, Session& sess) override {

        if (!sess.has("db_loaded")) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        const auto [where, text] = split_first(args.raw);
        BCAddr address;
        try {
            size_t used = 0;
            address = std::stoull(where, &used, 16);
            if (used != where.size()) throw std::invalid_argument(where);
        } catch (const std::logic_error&) {
            std::cerr << "No address has been provided!" << std::endl;
            return 0x1;
        }

        if (!remove && text.empty()) {
            const std::string comment = sess.database->comment_at(address);
            std::cout << (comment.empty() ? "No comment" : comment) << '\n';
            return 0x0;
        }

        try {
            sess.set_comment(address, remove ? "" : text);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Comment on an address: comment <address> [text], uncomment <address>";

private:
    const bool remove;
};

class ThreadsCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {
        BCDatabase* db = sess.database.get();
        if (!db) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }

        const BCTrace& trace = db->trace;
        for (size_t k = 0; k < trace.threads.size(); k++)
            std::cout << "thread " << trace.threads[k].thread << "\tfrom step " << trace.threads[k].begin
                << "\t" << trace.span_end(k) - trace.threads[k].begin << " steps\tstarts at "
                << db->store.get(get_id(trace.steps[trace.threads[k].begin]))->name << '\n';

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "List the threads of the trace";

};

class ClearCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {
        std::cout << "\033[2J\033[1;1H";
        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Clear the screen";

};

class TraceCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {
        BCDatabase* db = sess.database.get();
        if (!db) {
            std::cerr << "No database loaded!" << std::endl;
            return 0x3;
        }
        
        uint64_t start = 0;
        uint64_t n = 10;

        const bool TRACE_COLLAPSE_LOOP = false;

        if (start >= db->trace.size()) {
            std::cerr << "Invalid trace offset!" << std::endl;
            return 0x6;
        } else {
            for (int i=0;i<n;i++) {
                uint64_t offset = start + i;
                if (offset >= db->trace.size()) {
                    std::cout << "End of database\n";
                    break;
                } else {
                    BCTraceStep step = db->trace.steps[offset];
                    const BCThreadSpan& span = db->trace.threads[db->trace.span_of(offset)];
                    if (db->trace.threads.size() > 1 && offset == span.begin)
                        std::cout << "--- thread " << span.thread << '\n';
                    std::visit(Overload {
                        [&](BCObjectId id) {
                            std::cout << offset << '\t' << db->store.get(id)->name << '\n';
                        },
                        [&](BCLoopInstance li) {
                            if (TRACE_COLLAPSE_LOOP) {
                                std::cout << offset << '\t' << db->store.get_loop(li.loop_id)->name
                                    << " (x" << li.iterations << ")\n"; 
                            } else {
                                for (int iter=0;iter<li.iterations && i<n;iter++,i++) {
                                    std::cout << offset << '\t' << db->store.get_loop(li.loop_id)->name << '\n';
                                }
                            }
                        }
                    }, step);
                }
            }
        }

        return 0x0;

    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Display a specific amount of blocks from the code execution trace at a given offset";
};

class AddTraceCommand : public Command {
public:
    int exec(const CommandArgs& args, Session& sess) override {
        const std::string path = trimmed(args.raw);
        if (path.empty()) {
            std::cerr << "No path has been provided!" << std::endl;
            return 0x1;
        }
        if (!sess.project) {
            std::cerr << "Save the trace as a project first (saveproject)" << std::endl;
            return 0x3;
        }

        try {
            const BCImportStats s = sess.add_trace(path);
            std::cout << "\nImported as trace " << s.trace_id << "\n"
                << "Basic blocks: " << s.basic_blocks << " (" << s.basic_blocks_shared << " already known)\n"
                << "Blocks:       " << s.blocks << " used (" << s.blocks_shared << " already known, "
                    << s.blocks_new << " new), " << s.blocks_split << " split\n"
                << "Loops:        " << s.loops << " used (" << s.loops_shared << " already known, "
                    << s.loops_new << " new)\n"
                << "Syscalls:     " << s.syscalls << ", exceptions: " << s.exceptions << std::endl;
            if (s.files_referenced)
                std::cout << s.files_referenced << " new module file(s) are only referenced, not held by the project (see modules)" << std::endl;
            if (s.files_same_image)
                std::cout << s.files_same_image << " module file(s) differ from the project's but load the same image (they differ only in parts that are not loaded), and count as the same" << std::endl;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }
        return 0x0;
    }

    std::any output() const override { return NULL; }

    const std::string helpText = "Add a trace of the same program to the project";
};

// Lists the module files of the project. With main, user, all or none, makes the project hold exactly those
class ModulesCommand : public Command {
public:
    int exec(const CommandArgs& args, Session& sess) override {
        if (!sess.project) {
            std::cerr << "There is no project" << std::endl;
            return 0x3;
        }

        try {
            const std::string choice = trimmed(args.raw);
            std::vector<BCFileEntry> files = sess.project->file_entries();

            if (!choice.empty()) {
                std::set<int64_t> ids;
                for (const BCFileEntry& e : files) {
                    const bool pick = choice == "all" || (choice == "main" && e.main) || (choice == "user" && !e.system);
                    if (e.locked || (e.readable && pick)) ids.insert(e.id);
                }
                for (const std::string& name : sess.project->set_embedded(ids)) std::cerr << "Could not change " << name << std::endl;
                files = sess.project->file_entries();
            }

            for (const BCFileEntry& e : files)
                std::cout << (e.embedded ? "[x] " : "[ ] ") << e.name << (e.main ? " (main)" : "")
                    << (e.readable ? "" : " (missing)") << "\t" << e.packed_size << "\t" << e.path << std::endl;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }
        return 0x0;
    }

    std::any output() const override { return NULL; }

    const std::string helpText = "List the module files of the project, or choose which it holds";
};

class SaveAsCommand : public Command {
public:
    int exec(const CommandArgs& args, Session& sess) override {
        const std::string path = trimmed(args.raw);
        if (path.empty() || !sess.database) {
            std::cerr << "Load a trace or a project, and give the new path" << std::endl;
            return 0x1;
        }
        try {
            sess.save_project_as(path);
            std::cout << "\nSaved " << path << std::endl;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }
        return 0x0;
    }

    std::any output() const override { return NULL; }

    const std::string helpText = "Continue working on a copy of the project at another path";
};

class VerifyCommand : public Command {
public:
    int exec(const CommandArgs& args, Session& sess) override {
        const std::string path = trimmed(args.raw);
        if (!sess.database || path.empty()) {
            std::cerr << "Load a trace or a project, and give the trace file to compare it with" << std::endl;
            return 0x3;
        }

        try {
            const std::string difference = verify_trace(*sess.database, path, *sess.status_view);
            std::cout << "\n" << (difference.empty() ? "The shown trace is exactly the trace file" : "DIFFERENT: " + difference) << std::endl;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }
        return 0x0;
    }

    std::any output() const override { return NULL; }

    const std::string helpText = "Check the shown trace against a trace file";
};

// Without a number, lists the traces of the project
class UseTraceCommand : public Command {
public:
    int exec(const CommandArgs& args, Session& sess) override {
        if (!sess.project) {
            std::cerr << "There is no project" << std::endl;
            return 0x3;
        }

        const std::string text = trimmed(args.raw);
        try {
            if (text.empty()) {
                for (const auto& [id, name] : sess.project->traces())
                    std::cout << (id == sess.trace_id ? "* " : "  ") << id << "\t" << name << std::endl;
            } else {
                sess.select_trace(std::stoll(text));
                std::cout << "\nShowing trace " << text << std::endl;
            }
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 0x8;
        }
        return 0x0;
    }

    std::any output() const override { return NULL; }

    const std::string helpText = "Show another trace of the project, or list them";
};

const std::map<std::string, std::string> short_names = {
    { "lt", "loadtrace" },
    { "c", "clear" },
    { "b", "block" },
    { "a", "address" },
    { "s", "saveproject" },
    { "o", "openproject" },
    { "rn", "rename" },
    { "cm", "comment" },
    { "tr", "trace" },
    { "at", "addtrace" },
    { "ut", "usetrace" }
    // { "h", "help" }
};

const std::map<std::string, std::shared_ptr<Command>> commands = {
    { "loadtrace", std::make_shared<LoadTraceCommand>() },
    { "saveproject", std::make_shared<ProjectCommand>(true) },
    { "openproject", std::make_shared<ProjectCommand>(false) },
    { "rename", std::make_shared<RenameCommand>() },
    { "comment", std::make_shared<CommentCommand>(false) },
    { "uncomment", std::make_shared<CommentCommand>(true) },
    { "clear", std::make_shared<ClearCommand>() },
    { "block", std::make_shared<BlockDetailsCommand>() },
    { "address", std::make_shared<AddressCommand>() },
    { "trace", std::make_shared<TraceCommand>() },
    { "threads", std::make_shared<ThreadsCommand>() },
    { "addtrace", std::make_shared<AddTraceCommand>() },
    { "usetrace", std::make_shared<UseTraceCommand>() },
    { "verify", std::make_shared<VerifyCommand>() },
    { "saveas", std::make_shared<SaveAsCommand>() },
    { "modules", std::make_shared<ModulesCommand>() }
    // { "help", std::make_shared<HelpCommand>() }
};

class HelpCommand : public Command {
public:

    int exec(const CommandArgs& args, Session& sess) override {

        if (args.main_arg != "") {

            bool found = false;
            for (const auto& [short_name, long_name] : short_names) {
                if (long_name == args.main_arg) {
                    std::cout << long_name << ", " << short_name << " - " << commands.at(long_name)->helpText << std::endl;
                }
            }

            if (!found) {
                std::cerr << "The target command is invalid!" << std::endl;
                return 0x5;
            }

        } else {
            for (const auto& [short_name, long_name] : short_names) {
                std::cout << long_name << ", " << short_name << " - " << commands.at(long_name)->helpText << std::endl;
            }
        }

        return 0x0;
    }

    std::any output() const override {
        return NULL;
    }

    const std::string helpText = "Prints help on a specific command or lists commands";

};
