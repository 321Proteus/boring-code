#include "mcp/server.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include "model/system_module.hpp"
#include <exception>
#include <iostream>

using Json = BCMcpServer::Json;

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace {

// The simplifier recurses deeply on big expressions, as does the analysis that runs it when a trace is shown. The GUI
// gives its worker threads 64 MB for that, and so does this
struct StackJob {
    const std::function<void()>* work;
    std::exception_ptr error;

    void run() {
        try { (*work)(); } catch (...) { error = std::current_exception(); }
    }
};

void with_big_stack(const std::function<void()>& work) {
    StackJob job { &work, nullptr };
    const size_t stack = 64u * 1024 * 1024;

#ifdef _WIN32
    HANDLE thread = CreateThread(nullptr, stack, [](LPVOID arg) -> DWORD {
        static_cast<StackJob*>(arg)->run();
        return 0;
    }, &job, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) throw std::runtime_error("Cannot start a thread");
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack);
    pthread_t thread;
    const int started = pthread_create(&thread, &attributes, [](void* arg) -> void* {
        static_cast<StackJob*>(arg)->run();
        return nullptr;
    }, &job);
    pthread_attr_destroy(&attributes);
    if (started != 0) throw std::runtime_error("Cannot start a thread");
    pthread_join(thread, nullptr);
#endif
    if (job.error) std::rethrow_exception(job.error);
}

struct ToolError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const char* const SERVER_NAME = "boringcode";
const char* const SERVER_VERSION = "0.1";

const char* const INSTRUCTIONS =
    "BoringCode holds execution traces of one program, folded into basic blocks (BB), blocks (BLK_n: basic blocks that "
    "always ran one after another) and loops (LOOP_n). Refer to objects by their id: it never changes, not when the "
    "object is renamed and not between the traces of the project. Names are for reading only: they can be changed, and "
    "the name of a basic block is its address, which differs from trace to trace. Tools take an optional 'trace' "
    "(see list_traces). Addresses are the ones the program had in that trace. Start with project_info, featured_blocks "
    "and get_code; get_trace_steps walks the trace, and find_occurrences tells where an object ran.";

std::string hex(uint64_t value) {
    char text[32];
    snprintf(text, sizeof text, "0x%llx", (unsigned long long)value);
    return text;
}

const char* type_name(BCObjectType type) {
    switch (type) {
        case BCObjectType::BasicBlock: return "basic_block";
        case BCObjectType::Block: return "block";
        case BCObjectType::Loop: return "loop";
        case BCObjectType::Module: return "module";
        case BCObjectType::Syscall: return "syscall";
        case BCObjectType::Exception: return "exception";
    }
    return "?";
}

bool is_code(BCObjectType type) {
    return type == BCObjectType::BasicBlock || type == BCObjectType::Block || type == BCObjectType::Loop;
}

BCAddr parse_address(const Json& value) {
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (!value.is_string()) throw ToolError("An address is a hexadecimal string such as \"0x401000\"");

    const std::string text = value.get<std::string>();
    try {
        size_t used = 0;
        const BCAddr address = std::stoull(text, &used, 16);
        if (used == text.size()) return address;
    } catch (const std::logic_error&) {}
    throw ToolError("Not an address: " + text);
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

uint64_t number(const Json& args, const char* key, uint64_t fallback, uint64_t most) {
    auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_number_integer() || it->get<int64_t>() < 0) throw ToolError(std::string(key) + " must be a whole number");
    return std::min<uint64_t>(it->get<uint64_t>(), most);
}

Json string_property(const char* description) { return { { "type", "string" }, { "description", description } }; }
Json integer_property(const char* description) { return { { "type", "integer" }, { "description", description } }; }

const Json TRACE_PROPERTY = integer_property("Id of the trace to look at, see list_traces. The one shown last if left out");
const Json OBJECT_PROPERTY = { { "type", Json::array({ "integer", "string" }) },
    { "description", "The id of a block, basic block or loop, as given in the id fields of other results. A current name also works, "
        "but ids are stable across renames and traces" } };

Json reference(const BCObject& object) { return { { "id", object.id.raw }, { "name", object.name } }; }

}

// Warnings and errors of the analysis go to the agent and to stderr, never to stdout, which carries the protocol
class BCMcpServer::Status : public BCStatusViewModel {
public:
    explicit Status(std::vector<std::string>& warnings) : warnings(warnings) {}
    void setup_job(const std::string, uint64_t) override {}
    void update_job_progress(uint64_t) override {}
    void show_error(const std::string& message) override {
        std::cerr << message << std::endl;
        warnings.push_back(message);
    }
private:
    std::vector<std::string>& warnings;
};

BCMcpServer::BCMcpServer(const std::string& project_path, bool writable)
    : project_path_(project_path), writable_(writable), status_(std::make_unique<Status>(warnings_)) {
    session_.status_view = status_.get();
    add_tools();
}

BCMcpServer::~BCMcpServer() = default;

void BCMcpServer::open() {
    if (opened_) return;
    with_big_stack([this]() { session_.open_project(project_path_, status_.get()); });
    opened_ = true;
}

void BCMcpServer::use_trace(const Json& args) {
    open();
    auto it = args.find("trace");
    if (it == args.end() || it->is_null()) return;
    if (!it->is_number_integer()) throw ToolError("trace must be a trace id, see list_traces");

    const int64_t id = it->get<int64_t>();
    if (id == session_.trace_id) return;

    try {
        index_.reset();
        parents_.reset();
        with_big_stack([&]() { session_.select_trace(id, status_.get()); });
    } catch (const std::exception& e) {
        // Whatever was shown before may be gone
        throw ToolError(std::string("Trace ") + std::to_string(id) + " cannot be shown: " + e.what());
    }
}

BCObject* BCMcpServer::object_from(const Json& args, const char* key) {
    auto it = args.find(key);
    if (it == args.end()) throw ToolError(std::string("Missing ") + key);

    BCObject* object = nullptr;
    if (it->is_string()) object = session_.database->store.get_by_name(it->get<std::string>());
    else if (it->is_number_unsigned()) object = session_.database->store.get(BCObjectId(it->get<uint64_t>()));
    if (!object) throw ToolError("No such object: " + it->dump());
    return object;
}

Json BCMcpServer::location_of(BCAddr address) const {
    Json out = { { "address", hex(address) } };
    if (const BCModule* module = session_.database->store.get_module_by_addr(address)) {
        out["module"] = module->name;
        out["offset"] = hex(address - module->start);
    }
    return out;
}

const std::vector<BCObjectId>& BCMcpServer::parents_of(BCObjectId id) {
    if (!parents_) {
        parents_ = std::make_unique<std::unordered_map<uint64_t, std::vector<BCObjectId>>>();
        for (const auto& block : session_.database->store.blocks())
            for (const BCObject* member : block->members) (*parents_)[member->id.raw].push_back(block->id);
        for (const auto& loop : session_.database->store.loops())
            for (const BCObject* member : loop->body) (*parents_)[member->id.raw].push_back(loop->id);
    }
    static const std::vector<BCObjectId> none;
    auto it = parents_->find(id.raw);
    return it == parents_->end() ? none : it->second;
}

// The module an object's code is in, empty if it has none
std::string BCMcpServer::module_of(const BCObject* object) const {
    if (!object || !is_code(object->id.type())) return {};
    const BCModule* module = session_.database->store.get_module_by_addr(object->primary_addr());
    return module ? module->name : std::string();
}

Json BCMcpServer::first_warnings() const {
    const size_t shown = 8;
    Json out = Json::array();
    for (size_t i = 0; i < warnings_.size() && i < shown; i++) out.push_back(warnings_[i]);
    if (warnings_.size() > shown) out.push_back("... and " + std::to_string(warnings_.size() - shown) + " more");
    return out;
}

Json BCMcpServer::describe(const BCObject& object) const {
    Json out = { { "name", object.name }, { "type", type_name(object.id.type()) }, { "id", object.id.raw } };
    if (is_code(object.id.type())) out.update(location_of(object.primary_addr()));
    if (!object.symbol.empty()) out["symbol"] = object.symbol;
    if (object.usage_count.value) out["uses"] = object.usage_count.value;
    if (session_.database->user_names.count(object.id)) out["renamed"] = true;
    return out;
}

void BCMcpServer::add(const std::string& name, const std::string& description, Json properties,
        std::vector<std::string> required, std::function<Json(const Json&)> run, bool writes) {
    Json schema = { { "type", "object" }, { "properties", std::move(properties) } };
    if (!required.empty()) schema["required"] = required;
    tools_.push_back({ name, description, std::move(schema), writes, std::move(run) });
}

void BCMcpServer::add_tools() {

    add("project_info", "What the project holds: its traces, the one that is shown, whether names and comments can be "
        "changed, and any warnings from opening it.", Json::object(), {}, [this](const Json&) {
        open();
        Json traces = Json::array();
        for (const BCTraceInfo& info : session_.project->trace_infos())
            traces.push_back({ { "id", info.id }, { "name", info.name }, { "source", info.source.path } });

        const BCDatabase& db = *session_.database;
        return Json {
            { "project", project_path_ }, { "writable", writable_ }, { "traces", traces },
            { "shown_trace", session_.trace_id }, { "x64", db.x64 },
            { "modules", db.store.modules().size() }, { "basic_blocks", db.store.basic_blocks().size() },
            { "blocks", db.store.blocks().size() }, { "loops", db.store.loops().size() },
            { "steps", db.trace.size() }, { "warnings", first_warnings() }
        };
    });

    add("list_traces", "The traces of the project.", Json::object(), {}, [this](const Json&) {
        open();
        Json out = Json::array();
        for (const BCTraceInfo& info : session_.project->trace_infos())
            out.push_back({ { "id", info.id }, { "name", info.name }, { "source", info.source.path },
                { "shown", info.id == session_.trace_id } });
        return out;
    });

    add("list_modules", "The modules (executables and libraries) of a trace, with where they were mapped.",
        { { "trace", TRACE_PROPERTY } }, {}, [this](const Json& args) {
        use_trace(args);
        Json out = Json::array();
        for (const auto& module : session_.database->store.modules())
            out.push_back({ { "name", module->name }, { "path", module->path },
                { "start", hex(module->start) }, { "end", hex(module->end) } });
        return out;
    });

    add("get_object", "Details of a block, basic block or loop: where it is, what it consists of, what it is part of, what ran "
        "before and after it and how often. Use get_code for the instructions and find_occurrences for where it ran.",
        { { "object", OBJECT_PROPERTY }, { "trace", TRACE_PROPERTY } }, { "object" }, [this](const Json& args) {
        use_trace(args);
        const BCObject& object = *object_from(args);
        Json out = describe(object);

        // The most frequent first, and not all of a dispatcher's hundreds
        auto describe_list = [&](std::vector<Neighbor> list) {
            std::stable_sort(list.begin(), list.end(), [](const Neighbor& a, const Neighbor& b) { return a.count > b.count; });
            Json items = Json::array();
            for (const Neighbor& n : list) {
                if (items.size() >= 20) break;
                const BCObject* other = session_.database->store.get(n.id);
                Json item = { { "id", n.id.raw }, { "name", other ? other->name : n.name }, { "count", n.count } };
                items.push_back(item);
            }
            return Json { { "total", list.size() }, { "most_frequent", items } };
        };

        if (const BCBlock* block = dynamic_cast<const BCBlock*>(&object)) {
            Json members = Json::array();
            for (const BCObject* member : block->members) {
                if (members.size() >= 200) break;
                Json item = reference(*member);
                item["address"] = hex(member->primary_addr());
                members.push_back(item);
            }
            out["members"] = members;
            out["member_count"] = block->members.size();
            out["instructions"] = block->instr_count.value;
        } else if (const BCLoop* loop = dynamic_cast<const BCLoop*>(&object)) {
            Json body = Json::array();
            for (size_t i = 0; i < loop->body.size() && i < 200; i++) {
                Json item = reference(*loop->body[i]);
                if (loop->body_iterations[i]) item["iterations"] = loop->body_iterations[i];
                body.push_back(item);
            }
            out["body"] = body;
        }

        if (is_code(object.id.type())) {
            Json parents = Json::array();
            const std::vector<BCObjectId>& of = parents_of(object.id);
            for (const BCObjectId parent : of) {
                if (parents.size() >= 50) break;
                if (const BCObject* p = session_.database->store.get(parent)) {
                    Json item = reference(*p);
                    item["type"] = type_name(parent.type());
                    parents.push_back(item);
                }
            }
            out["part_of"] = parents;
            if (of.size() > parents.size()) out["part_of_total"] = of.size();
            out["previous"] = describe_list(object.prevs);
            out["next"] = describe_list(object.nexts);
        }
        return out;
    });

    add("get_code", "The disassembly of a block, basic block or loop, with the comments on it.",
        { { "object", OBJECT_PROPERTY }, { "trace", TRACE_PROPERTY },
          { "max_instructions", integer_property("Stop after this many instructions, 500 if left out") } },
        { "object" }, [this](const Json& args) {
        use_trace(args);
        const BCObject& object = *object_from(args);
        if (!is_code(object.id.type())) throw ToolError(object.name + " has no code");

        const uint64_t limit = number(args, "max_instructions", 500, 5000);
        const BCDatabase& db = *session_.database;
        std::string text;
        uint64_t count = 0;
        for (const BCAddr address : object.get_code_addrs()) {
            BCCodeProvider* provider = session_.provider_registry->find(address);
            const BCBasicBlock* bb = db.store.get_bb_by_addr(address);
            text += "; " + (bb ? bb->name : hex(address)) + (provider ? "" : " (code not available)") + "\n";
            if (!provider) continue;

            for (const BCInstruction& in : provider->get_bb(address)) {
                if (count++ >= limit) return Json(text + "; ... stopped after " + std::to_string(limit) + " instructions\n");
                text += hex(in.va) + "  " + in.mnemonic + (in.op_str.empty() ? "" : " " + in.op_str);
                const std::string comment = db.comment_at(in.va);
                if (!comment.empty()) text += "  ; " + comment;
                text += "\n";
            }
        }
        return Json(text);
    });

    add("lookup_address", "The basic block, blocks and loops that an address belongs to.",
        { { "address", string_property("Hexadecimal address in the trace, such as 0x401000") }, { "trace", TRACE_PROPERTY } },
        { "address" }, [this](const Json& args) {
        use_trace(args);
        if (!index_) index_ = std::make_unique<BCAddressIndex>(*session_.database, session_.provider_registry.get());

        const BCAddr address = parse_address(args.at("address"));
        Json out = Json::array();
        for (const BCAddressMatch& m : index_->find(address)) {
            Json match = { { "basic_block", reference(*m.bb) }, { "offset", hex(m.offset) }, { "mid_instruction", m.mid_instruction } };
            match["blocks"] = Json::array();
            for (const BCBlock* b : m.blocks) match["blocks"].push_back(reference(*b));
            match["loops"] = Json::array();
            for (const BCLoop* l : m.loops) match["loops"].push_back(reference(*l));
            out.push_back(match);
        }
        return out;
    });

    add("featured_blocks", "Blocks that are worth a look, best first, each with the reasons why (large, frequent, "
        "suspicious, repetitive and what the rules pick).",
        { { "trace", TRACE_PROPERTY }, { "limit", integer_property("At most this many, 30 if left out") },
          { "reason", string_property("Only blocks picked for this reason, e.g. Suspicious, Repetitive, or a rule category") } },
        {}, [this](const Json& args) {
        use_trace(args);
        const uint64_t limit = number(args, "limit", 30, 500);
        const std::string reason = lower(args.value("reason", std::string()));

        std::vector<const BCFeaturedEntry*> entries;
        for (const BCFeaturedEntry& entry : session_.featured) {
            bool wanted = reason.empty();
            for (const BCFeature& f : entry.features)
                if (lower(feature_name(f.kind)) == reason || lower(f.category) == reason) wanted = true;
            if (wanted) entries.push_back(&entry);
        }
        std::stable_sort(entries.begin(), entries.end(), [](const BCFeaturedEntry* a, const BCFeaturedEntry* b) { return a->score > b->score; });

        Json out = Json::array();
        for (const BCFeaturedEntry* entry : entries) {
            if (out.size() >= limit) break;
            const BCObject* object = session_.database->store.get(entry->id);
            if (!object) continue;

            Json item = describe(*object);
            item["score"] = entry->score;
            item["instructions"] = entry->instr_count;
            item["neighbors"] = entry->neighbors;
            item["reasons"] = Json::array();
            for (const BCFeature& f : entry->features) item["reasons"].push_back(f.reason);
            out.push_back(item);
        }
        return out;
    });

    add("get_trace_steps", "The order things ran in. Each step has the id and name of a block, basic block or loop, "
        "its module, and for a loop how many times it ran. The index counts steps of the thread from 0. A trace of "
        "several threads is read one thread at a time. Filters skip steps and give a next_offset to carry on from.",
        { { "trace", TRACE_PROPERTY }, { "thread", integer_property("Index of the thread (see the threads in the answer), 0 if left out") },
          { "offset", integer_property("The index to start from, 0 if left out") },
          { "limit", integer_property("At most this many steps, 100 if left out") },
          { "module", string_property("Only steps in this module, e.g. the program's own executable") },
          { "skip_libraries", { { "type", "boolean" }, { "description", "Leave out steps in system libraries and in the tracer" } } } },
        {}, [this](const Json& args) {
        use_trace(args);
        const BCTrace& trace = session_.database->trace;
        const BCObjectStore& store = session_.database->store;

        Json threads = Json::array();
        for (size_t i = 0; i < trace.threads.size(); i++)
            threads.push_back({ { "index", i }, { "thread_id", trace.threads[i].thread }, { "steps", trace.span_end(i) - trace.threads[i].begin } });

        const uint64_t span = number(args, "thread", 0, UINT32_MAX);
        if (trace.size() && span >= trace.threads.size()) throw ToolError("No such thread");
        const size_t begin = trace.size() ? trace.threads[span].begin : 0;
        const size_t end = trace.size() ? trace.span_end(span) : 0;

        const uint64_t offset = number(args, "offset", 0, UINT64_MAX);
        const uint64_t limit = number(args, "limit", 100, 2000);
        const std::string wanted = lower(args.value("module", std::string()));
        const bool skip_libraries = args.value("skip_libraries", false);

        // Whether the module of each step is known is looked up once per module
        std::unordered_map<const BCModule*, bool> library;
        Json steps = Json::array();
        uint64_t i = offset;
        for (; begin + i < end && steps.size() < limit; i++) {
            const BCTraceStep& step = trace.steps[begin + i];
            const BCObject* object = store.get(get_id(step));
            const BCModule* module = object && is_code(object->id.type()) ? store.get_module_by_addr(object->primary_addr()) : nullptr;

            if (!wanted.empty() && (!module || lower(module->name) != wanted)) continue;
            if (skip_libraries && module) {
                auto known = library.find(module);
                if (known == library.end()) known = library.emplace(module, is_system_module(*module)).first;
                if (known->second) continue;
            }

            Json item = { { "index", i }, { "id", get_id(step).raw }, { "name", object ? object->name : "?" } };
            if (module) item["module"] = module->name;
            if (const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&step)) item["iterations"] = loop->iterations;
            steps.push_back(item);
        }
        Json out = { { "threads", threads }, { "thread", span }, { "total", end - begin }, { "steps", steps } };
        if (begin + i < end) out["next_offset"] = i;
        return out;
    });

    add("find_occurrences", "Where an object ran in a trace: the steps it is in, directly or through the block or loop "
        "that contains it, and how many times it ran there. A loop step says how many times the object ran in all of its "
        "iterations. Use the index with get_trace_steps to see what is around it.",
        { { "object", OBJECT_PROPERTY }, { "trace", TRACE_PROPERTY },
          { "thread", integer_property("Only this thread (see get_trace_steps), all of them if left out") },
          { "offset", integer_property("Skip this many occurrences, 0 if left out") },
          { "limit", integer_property("At most this many occurrences, 50 if left out") } },
        { "object" }, [this](const Json& args) {
        use_trace(args);
        const BCObject& target = *object_from(args);
        if (!is_code(target.id.type())) throw ToolError(target.name + " has no code and does not occur in a trace as one");

        const BCDatabase& db = *session_.database;
        const BCTrace& trace = db.trace;
        const uint64_t offset = number(args, "offset", 0, UINT64_MAX);
        const uint64_t limit = number(args, "limit", 50, 1000);
        const bool one_thread = args.contains("thread") && !args["thread"].is_null();
        const uint64_t only_thread = number(args, "thread", 0, UINT32_MAX);

        // How often the target runs when the object runs once. For a loop, that is in one iteration of it
        std::unordered_map<uint64_t, uint64_t> memo;
        std::function<uint64_t(BCObjectId)> once = [&](BCObjectId id) -> uint64_t {
            if (id == target.id) return 1;
            if (id.type() != BCObjectType::Block && id.type() != BCObjectType::Loop) return 0;
            auto known = memo.find(id.raw);
            if (known != memo.end()) return known->second;

            uint64_t count = 0;
            if (id.type() == BCObjectType::Block) {
                for (const BCObject* member : db.store.get_block(id)->members) count += member->id == target.id;
            } else {
                const BCLoop* loop = db.store.get_loop(id);
                for (size_t k = 0; k < loop->raw_body.size(); k++) {
                    const uint64_t inner = once(loop->raw_body[k]);
                    // A loop that is the target counts as one run each time it is entered, however often it iterates
                    const bool iterates = loop->raw_body[k].type() == BCObjectType::Loop && loop->raw_body[k] != target.id;
                    count += inner * (iterates && loop->body_iterations[k] ? loop->body_iterations[k] : 1);
                }
            }
            return memo[id.raw] = count;
        };

        Json found = Json::array();
        uint64_t total_runs = 0, steps_with = 0, skipped = 0;
        for (size_t t = 0; t < trace.threads.size() || (t == 0 && trace.threads.empty()); t++) {
            if (one_thread && t != only_thread) continue;
            const size_t begin = trace.threads.empty() ? 0 : trace.threads[t].begin;
            const size_t end = trace.threads.empty() ? trace.size() : trace.span_end(t);

            for (size_t i = begin; i < end; i++) {
                const BCTraceStep& step = trace.steps[i];
                const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&step);
                // A loop of the target is one run of it per instance, whatever it iterates
                const uint64_t runs = (loop && get_id(step) != target.id) ? once(get_id(step)) * loop->iterations : once(get_id(step));
                if (!runs) continue;

                total_runs += runs;
                steps_with++;
                if (skipped < offset) { skipped++; continue; }
                if (found.size() >= limit) continue;

                const BCObject* via = db.store.get(get_id(step));
                Json item = { { "thread", t }, { "index", i - begin }, { "runs", runs } };
                if (get_id(step) != target.id && via) item["through"] = reference(*via);
                if (loop) item["iterations"] = loop->iterations;     // of the loop that is the step
                found.push_back(item);
            }
        }

        Json out = describe(target);
        out["total_runs"] = total_runs;
        out["steps"] = steps_with;
        out["occurrences"] = found;
        if (skipped + found.size() < steps_with) out["next_offset"] = skipped + found.size();
        return out;
    });

    if (analysis_available()) add("simplify", "Works out what a run of code does as a whole, in terms of the values from before it "
        "(Triton). Give the steps of a trace by index (get_trace_steps), or a list of object ids in the order they ran. "
        "A loop counts as one iteration. Nothing is assumed about the values of registers and memory, except that "
        "different pointers do not overlap.",
        { { "trace", TRACE_PROPERTY },
          { "thread", integer_property("Thread of the steps, 0 if left out") },
          { "from", integer_property("Index of the first step") },
          { "to", integer_property("Index of the last step, included. At most 500 steps") },
          { "objects", { { "type", "array" }, { "items", { { "type", "integer" } } },
              { "description", "Ids of blocks, basic blocks or loops in the order they ran, instead of from and to" } } },
          { "flags", { { "type", "boolean" }, { "description", "Also give the effects on the CPU flags, left out by default" } } },
          { "max_length", integer_property("Longest expression to give in full, 600 if left out. Longer ones are cut") } },
        {}, [this](const Json& args) {
        use_trace(args);
        const BCDatabase& db = *session_.database;

        std::vector<BCObjectId> ids;
        if (args.contains("objects")) {
            if (!args["objects"].is_array()) throw ToolError("objects is a list of ids");
            for (const Json& id : args["objects"]) {
                const BCObject* object = id.is_number_unsigned() ? db.store.get(BCObjectId(id.get<uint64_t>())) : nullptr;
                if (!object) throw ToolError("No such object: " + id.dump());
                ids.push_back(object->id);
            }
        } else if (args.contains("from") && args.contains("to")) {
            const BCTrace& trace = db.trace;
            const uint64_t span = number(args, "thread", 0, UINT32_MAX);
            if (!trace.size() || span >= trace.threads.size()) throw ToolError("No such thread");

            const uint64_t from = number(args, "from", 0, UINT64_MAX), to = number(args, "to", 0, UINT64_MAX);
            const size_t begin = trace.threads[span].begin, count = trace.span_end(span) - begin;
            if (from > to || to >= count) throw ToolError("The steps must lie within 0 and " + std::to_string(count - 1));
            if (to - from >= 500) throw ToolError("At most 500 steps at once");
            for (uint64_t i = from; i <= to; i++) ids.push_back(get_id(trace.steps[begin + i]));
        } else {
            throw ToolError("Give from and to, or objects");
        }
        if (ids.empty()) throw ToolError("Nothing to simplify");

        // Like the selection in the GUI
        std::vector<std::vector<BCInstruction>> path;
        std::vector<std::string> notes;
        bool x64 = db.x64;
        for (const BCObjectId id : ids) {
            const BCObject* object = db.store.get(id);
            if (id.type() == BCObjectType::Loop) notes.push_back("Only one iteration of " + object->name + " is shown");
            if (id.type() == BCObjectType::Syscall) notes.push_back(object->name + " is not modelled");
            for (const BCAddr address : object->get_code_addrs()) {
                BCCodeProvider* provider = session_.provider_registry->find(address);
                if (provider) x64 = provider->is_64bit();
                else notes.push_back("The code of " + object->name + " at " + hex(address) + " is not available");
                path.push_back(provider ? provider->get_bb(address) : std::vector<BCInstruction>{});
            }
        }

        BCSimplified result;
        with_big_stack([&]() { result = simplify_path(path, x64); });
        if (!result.error.empty()) throw ToolError("Could not simplify: " + result.error);

        static const std::set<std::string> flag_names = { "cf", "pf", "af", "zf", "sf", "of", "df" };
        const bool flags = args.value("flags", false);
        const size_t limit = number(args, "max_length", 600, 100000);
        auto cut = [&](const std::string& text) {
            return text.size() <= limit ? text : text.substr(0, limit) + "... [" + std::to_string(text.size()) + " characters]";
        };

        Json effects = Json::array();
        size_t hidden = 0;
        for (const BCEffect& effect : result.effects) {
            if (!flags && flag_names.count(effect.target)) { hidden++; continue; }
            Json item = { { "target", effect.target }, { "value", cut(effect.value) } };
            if (!effect.where.empty()) {
                item["where"] = Json::array();
                for (const std::string& definition : effect.where) item["where"].push_back(cut(definition));
            }
            effects.push_back(item);
        }

        for (const std::string& note : result.notes) notes.push_back(note);
        Json out = { { "instructions", result.instructions }, { "effects", effects }, { "notes", notes } };
        if (hidden) out["flag_effects_left_out"] = hidden;
        return out;
    });

    add("search_objects", "Finds blocks, basic blocks and loops by part of their name, for instance a name an analyst gave.",
        { { "query", string_property("Part of the name, any case") }, { "trace", TRACE_PROPERTY },
          { "limit", integer_property("At most this many, 50 if left out") } },
        { "query" }, [this](const Json& args) {
        use_trace(args);
        const std::string query = lower(args.at("query").get<std::string>());
        const uint64_t limit = number(args, "limit", 50, 500);
        const BCObjectStore& store = session_.database->store;

        Json out = Json::array();
        auto scan = [&](const auto& list) {
            for (const auto& object : list) {
                if (out.size() >= limit) return;
                if (lower(object->name).find(query) != std::string::npos) out.push_back(describe(*object));
            }
        };
        scan(store.blocks());
        scan(store.loops());
        scan(store.basic_blocks());
        return out;
    });

    add("list_comments", "The comments that were written on addresses of the project.", Json::object(), {}, [this](const Json&) {
        open();
        Json out = Json::array();
        for (const auto& [location, text] : session_.database->comments) {
            Json item = { { "offset", hex(location.offset) }, { "text", text } };
            for (const auto& module : session_.database->store.modules())
                if ((int64_t)module->index == location.module) item["module"] = module->name;
            out.push_back(item);
        }
        return out;
    });

    add("rename_object", "Gives a block, basic block or loop a name that says what it does. The name must be new, and it "
        "stays in the project.", { { "object", OBJECT_PROPERTY }, { "name", string_property("The new name") } },
        { "object", "name" }, [this](const Json& args) {
        open();
        BCObject* object = object_from(args);
        const std::string old_name = object->name;
        if (!session_.rename(object->id, args.at("name").get<std::string>())) throw ToolError("The name is empty or taken by another object");
        return Json { { "id", object->id.raw }, { "was", old_name }, { "now", object->name } };
    }, true);

    add("set_comment", "Writes a comment on an address. An empty text removes it.",
        { { "address", string_property("Hexadecimal address in the shown trace") }, { "text", string_property("The comment") },
          { "trace", TRACE_PROPERTY } }, { "address", "text" }, [this](const Json& args) {
        use_trace(args);
        const BCAddr address = parse_address(args.at("address"));
        if (!session_.database->store.get_module_by_addr(address)) throw ToolError("The address is in no module of the trace");
        session_.set_comment(address, args.at("text").get<std::string>());
        return Json("done");
    }, true);
}

Json BCMcpServer::call_tool(const Json& params) {
    const std::string name = params.value("name", std::string());
    const Json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : Json::object();

    Json result = { { "content", Json::array() } };
    auto reply = [&](const std::string& text, bool failed) {
        result["content"].push_back({ { "type", "text" }, { "text", text } });
        if (failed) result["isError"] = true;
        return result;
    };

    for (const Tool& tool : tools_) {
        if (tool.name != name) continue;
        if (tool.writes && !writable_) return reply("This server is read-only. Start it with --write to change the project", true);

        try {
            const Json out = tool.run(args);
            return reply(out.is_string() ? out.get<std::string>() : out.dump(), false);
        } catch (const ToolError& e) {
            return reply(e.what(), true);
        } catch (const Json::exception& e) {
            return reply(std::string("Bad arguments: ") + e.what(), true);
        } catch (const std::exception& e) {
            return reply(std::string("Error: ") + e.what(), true);
        }
    }
    return reply("No such tool: " + name, true);
}

Json BCMcpServer::respond(const Json& request) {
    const std::string method = request.value("method", std::string());
    const Json params = request.contains("params") && request["params"].is_object() ? request["params"] : Json::object();

    auto fail = [&](int code, const std::string& message) {
        return Json { { "jsonrpc", "2.0" }, { "id", request["id"] }, { "error", { { "code", code }, { "message", message } } } };
    };
    auto ok = [&](Json result) { return Json { { "jsonrpc", "2.0" }, { "id", request["id"] }, { "result", std::move(result) } }; };

    if (method == "initialize") {
        static const std::vector<std::string> known = { "2025-06-18", "2025-03-26", "2024-11-05" };
        std::string version = params.value("protocolVersion", std::string());
        if (std::find(known.begin(), known.end(), version) == known.end()) version = known.front();
        return ok({ { "protocolVersion", version }, { "capabilities", { { "tools", Json::object() } } },
            { "serverInfo", { { "name", SERVER_NAME }, { "version", SERVER_VERSION } } }, { "instructions", INSTRUCTIONS } });
    }
    if (method == "ping") return ok(Json::object());
    if (method == "tools/list") {
        Json list = Json::array();
        for (const Tool& tool : tools_) {
            if (tool.writes && !writable_) continue;
            list.push_back({ { "name", tool.name }, { "description", tool.description }, { "inputSchema", tool.schema },
                { "annotations", { { "readOnlyHint", !tool.writes } } } });
        }
        return ok({ { "tools", list } });
    }
    if (method == "tools/call") return ok(call_tool(params));

    return fail(-32601, "Method not found: " + method);
}

std::string BCMcpServer::handle(const std::string& message) {
    const Json request = Json::parse(message, nullptr, false);
    if (request.is_discarded() || !request.is_object())
        return Json { { "jsonrpc", "2.0" }, { "id", nullptr }, { "error", { { "code", -32700 }, { "message", "Parse error" } } } }.dump();

    if (!request.contains("id")) return {};      // a notification, such as notifications/initialized
    return respond(request).dump();
}
