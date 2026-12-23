#include "project/project.hpp"
#include "model/system_module.hpp"
#include "util/file_type.hpp"
#include "util/hash.hpp"
#include "format/format.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <cstring>
#include <filesystem>
#include <sqlite3.h>
#include <stdexcept>
#include <zlib.h>

namespace {

constexpr int SCHEMA_VERSION = 6;


const char* SCHEMA = R"sql(
    CREATE TABLE meta (key TEXT PRIMARY KEY, value);
    CREATE TABLE files (id INTEGER PRIMARY KEY, name TEXT, path TEXT, origin TEXT, crc INTEGER, data BLOB);
    CREATE TABLE mappings (trace INTEGER, id INTEGER, file INTEGER, start INTEGER, end INTEGER, name TEXT, path TEXT,
        PRIMARY KEY (trace, id));
    CREATE TABLE syscall_defs (id INTEGER PRIMARY KEY, sysnum INTEGER, name TEXT);
    CREATE TABLE syscalls (id INTEGER PRIMARY KEY, def_id INTEGER, gateway INTEGER, args BLOB, mems BLOB);
    CREATE TABLE exceptions (id INTEGER PRIMARY KEY, info BLOB);
    CREATE TABLE objects (type INTEGER, id INTEGER, module INTEGER, offset INTEGER, members BLOB, iterations BLOB,
        PRIMARY KEY (type, id));
    CREATE TABLE traces (id INTEGER PRIMARY KEY, name TEXT, source_path TEXT, source_size INTEGER, source_crc INTEGER,
        steps BLOB, threads BLOB);
    CREATE TABLE names (object INTEGER PRIMARY KEY, name TEXT);
    CREATE TABLE comments (module INTEGER, offset INTEGER, text TEXT, PRIMARY KEY (module, offset));
)sql";

[[noreturn]] void fail(sqlite3* db, const std::string& what) {
    throw std::runtime_error(what + ": " + (db ? sqlite3_errmsg(db) : "out of memory"));
}

void execute(sqlite3* db, const std::string& sql) {
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) fail(db, "Project database");
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) fail(db, "Project database");
    }
    ~Statement() { sqlite3_finalize(st); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    Statement& bind(int64_t v) { check(sqlite3_bind_int64(st, ++bound, v)); return *this; }
    Statement& bind(const std::string& v) {
        check(sqlite3_bind_text(st, ++bound, v.data(), (int)v.size(), SQLITE_TRANSIENT));
        return *this;
    }
    Statement& bind(const std::vector<uint8_t>& v) {
        check(sqlite3_bind_blob64(st, ++bound, v.empty() ? (const void*)"" : v.data(), v.size(), SQLITE_TRANSIENT));
        return *this;
    }
    Statement& bind_null() { check(sqlite3_bind_null(st, ++bound)); return *this; }

    // True while there is a row
    bool step() {
        const int result = sqlite3_step(st);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) fail(db, "Project database");
        return false;
    }
    // Runs a statement that returns nothing and makes it ready for the next values
    void run() {
        step();
        sqlite3_reset(st);
        bound = 0;
    }

    int64_t integer(int column) const { return sqlite3_column_int64(st, column); }
    bool is_null(int column) const { return sqlite3_column_type(st, column) == SQLITE_NULL; }
    std::string text(int column) const {
        const unsigned char* p = sqlite3_column_text(st, column);
        return p ? std::string((const char*)p, sqlite3_column_bytes(st, column)) : std::string();
    }
    std::vector<uint8_t> blob(int column) const {
        const uint8_t* p = (const uint8_t*)sqlite3_column_blob(st, column);
        return { p, p + sqlite3_column_bytes(st, column) };
    }

private:
    void check(int result) { if (result != SQLITE_OK) fail(db, "Project database"); }

    sqlite3* db;
    sqlite3_stmt* st = nullptr;
    int bound = 0;
};

// Byte buffers, little-endian like the trace itself

template <typename T>
void put(std::vector<uint8_t>& out, const T& value) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), p, p + sizeof(T));
}

struct Reader {
    const std::vector<uint8_t>& in;
    size_t at = 0;

    bool done() const { return at >= in.size(); }

    const uint8_t* take(size_t size) {
        if (size > in.size() - at) throw std::runtime_error("The project file is corrupted (short record)");
        const uint8_t* p = in.data() + at;
        at += size;
        return p;
    }

    template <typename T>
    T get() {
        T value;
        std::memcpy(&value, take(sizeof(T)), sizeof(T));
        return value;
    }
};

// The unpacked size followed by the zlib stream
std::vector<uint8_t> pack(const uint8_t* data, size_t size) {
    uLongf length = compressBound((uLong)size);
    std::vector<uint8_t> out(sizeof(uint64_t) + length);

    const uint64_t original = size;
    std::memcpy(out.data(), &original, sizeof(original));
    if (compress(out.data() + sizeof(original), &length, data, (uLong)size) != Z_OK)
        throw std::runtime_error("Compression failed");

    out.resize(sizeof(original) + length);
    return out;
}

std::vector<uint8_t> pack(const std::vector<uint8_t>& data) { return pack(data.data(), data.size()); }

// Like pack, for data too large to do on one thread or to hold unpacked. fill(from, size, out) writes that part of it.
// The blocks are compressed on their own and joined, which makes an ordinary zlib stream. Block borders are at
// multiples of unit. progress is called with the packed part of size, on this thread
std::vector<uint8_t> pack_blocks(uint64_t size, size_t unit, const std::function<void(uint64_t, size_t, uint8_t*)>& fill,
        const std::function<void(uint64_t)>& progress) {

    struct Block { std::vector<uint8_t> packed; uLong adler = 0; size_t size = 0; };

    const uint64_t block_size = (4u << 20) / unit * unit;
    std::vector<Block> blocks((size_t)std::max<uint64_t>(1, (size + block_size - 1) / block_size));

    std::atomic<size_t> next { 0 };
    std::atomic<uint64_t> done { 0 };
    std::exception_ptr failure;
    std::mutex failure_lock;

    auto work = [&]() {
        try {
            std::vector<uint8_t> raw;
            for (size_t k = next++; k < blocks.size(); k = next++) {
                Block& block = blocks[k];
                const uint64_t from = k * block_size;
                block.size = (size_t)std::min<uint64_t>(block_size, size - from);
                raw.resize(block.size);
                fill(from, block.size, raw.data());
                block.adler = adler32(adler32(0L, Z_NULL, 0), raw.data(), (uInt)block.size);

                z_stream z {};
                if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
                    throw std::runtime_error("Compression failed");
                std::vector<uint8_t> out;
                int result = Z_MEM_ERROR;
                try {
                    out.resize(deflateBound(&z, (uLong)block.size) + 16);       // and the flush marker
                    z.next_in = raw.data();
                    z.avail_in = (uInt)block.size;
                    z.next_out = out.data();
                    z.avail_out = (uInt)out.size();
                    result = deflate(&z, k + 1 == blocks.size() ? Z_FINISH : Z_SYNC_FLUSH);
                } catch (...) {
                    deflateEnd(&z);
                    throw;
                }
                const bool complete = result == (k + 1 == blocks.size() ? Z_STREAM_END : Z_OK) && !z.avail_in && z.avail_out;
                out.resize(out.size() - z.avail_out);
                deflateEnd(&z);
                if (!complete) throw std::runtime_error("Compression failed");

                block.packed.assign(out.begin(), out.end());
                done += block.size;
            }
        } catch (...) {
            std::lock_guard<std::mutex> lock(failure_lock);
            if (!failure) failure = std::current_exception();
            next = blocks.size();
        }
    };

    const size_t threads = std::min<size_t>(blocks.size(), std::max(1u, std::thread::hardware_concurrency()));
    if (threads == 1) {
        work();
    } else {
        std::atomic<size_t> running { threads };
        std::vector<std::thread> pool;
        try {
            for (size_t t = 0; t < threads; t++) pool.emplace_back([&]() { work(); running--; });
        } catch (const std::system_error&) {        // go on with those that could be started
            running -= threads - pool.size();
            if (pool.empty()) work();
        }
        while (running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            progress(done);
        }
        for (std::thread& thread : pool) thread.join();
    }
    if (failure) std::rethrow_exception(failure);
    progress(size);

    size_t total = sizeof(uint64_t) + 2 + 4;
    for (const Block& block : blocks) total += block.packed.size();
    std::vector<uint8_t> out;
    out.reserve(total);
    put(out, size);
    out.push_back(0x78);
    out.push_back(0x9C);
    uLong adler = adler32(0L, Z_NULL, 0);
    for (Block& block : blocks) {
        out.insert(out.end(), block.packed.begin(), block.packed.end());
        adler = adler32_combine(adler, block.adler, (z_off_t)block.size);
        std::vector<uint8_t>().swap(block.packed);
    }
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back((uint8_t)(adler >> shift));
    return out;
}

std::vector<uint8_t> unpack(const std::vector<uint8_t>& in) {
    Reader r { in };
    const uint64_t size = r.get<uint64_t>();
    // zlib cannot expand data further than about 1032 times
    if (size > (uint64_t)in.size() * 1100) throw std::runtime_error("The project file is corrupted (bad size)");

    std::vector<uint8_t> out(size);

    // In parts, as zlib counts in 32 bits
    z_stream z {};
    if (inflateInit(&z) != Z_OK) throw std::runtime_error("Decompression failed");
    constexpr size_t PART = 1u << 30;
    size_t read = sizeof(uint64_t), written = 0;
    uint8_t none = 0;
    int result = Z_OK;
    while (result == Z_OK) {
        const uInt give = (uInt)std::min(PART, in.size() - read), room = (uInt)std::min(PART, out.size() - written);
        z.next_in = const_cast<Bytef*>(in.data() + read);
        z.avail_in = give;
        z.next_out = room ? out.data() + written : &none;
        z.avail_out = room;
        result = inflate(&z, Z_NO_FLUSH);
        read += give - z.avail_in;
        written += room - z.avail_out;
    }
    inflateEnd(&z);
    if (result != Z_STREAM_END || written != size) throw std::runtime_error("The project file is corrupted (bad compressed data)");
    return out;
}

uint32_t crc_of(const MappedFile& file) {
    return (uint32_t)crc32(crc32(0L, Z_NULL, 0), file.data(), (uInt)file.size());
}

// Where the file can be read from again: the place the analysis read it from, or its own path. Empty if neither
// has the file as it was
std::string find_again(const std::string& origin, const std::string& path, uint32_t crc);

bool recoverable_at(const std::string& path, uint32_t crc) {
    std::error_code ignored;
    return std::filesystem::is_regular_file(path, ignored) && (uint32_t)calculate_file_crc32(path) == crc;
}

std::string find_again(const std::string& origin, const std::string& path, uint32_t crc) {
    if (!origin.empty() && recoverable_at(origin, crc)) return origin;
    return recoverable_at(path, crc) ? path : std::string();
}

bool needs_embedding(const BCModule& module, const std::string& origin, uint32_t crc) {
    return !is_system_module(module) || find_again(origin, module.path, crc).empty();
}

std::vector<uint8_t> pack_ids(const std::vector<BCObjectId>& ids) {
    std::vector<uint8_t> out;
    for (const BCObjectId id : ids) put(out, id.raw);
    return pack(out);
}

std::vector<BCObjectId> unpack_ids(const std::vector<uint8_t>& packed) {
    const std::vector<uint8_t> bytes = unpack(packed);
    std::vector<BCObjectId> ids;
    for (Reader r { bytes }; !r.done();) ids.push_back(BCObjectId(r.get<uint64_t>()));
    return ids;
}

} // namespace

BCTraceSource fingerprint_of(const std::string& path) {
    BCTraceSource source;
    source.path = path;

    std::error_code ignored;
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path), ignored);
    if (ignored) return source;

    source.size = (int64_t)size;
    source.crc = (uint32_t)calculate_file_crc32(path);
    return source;
}

std::shared_ptr<MappedFile> open_image_file(const BCImageFile& file) {
    if (!file.has_crc) return nullptr;
    if (!file.data.empty()) return std::make_shared<MappedFile>(unpack(file.data));
    const std::string where = find_again(file.origin, file.path, file.crc);
    return where.empty() ? nullptr : std::make_shared<MappedFile>(where);
}

BCImageFile make_image_file(const BCModule& module, const MappedFile* file, bool embed) {
    BCImageFile stored;
    stored.name = module.name;
    stored.path = module.path;
    if (!file) return stored;

    stored.has_crc = true;
    stored.crc = crc_of(*file);
    if (file->path() != module.path) stored.origin = file->path();
    if (embed ? needs_embedding(module, stored.origin, stored.crc) : find_again(stored.origin, module.path, stored.crc).empty())
        stored.data = pack(file->data(), file->size());
    return stored;
}

BCProjectContent make_content(const std::string& trace_name, const BCDatabase& db, const std::string& rules,
        const BCModuleFiles& files, const BCTraceSource& source, bool embed) {

    BCProjectContent content;
    content.rules = rules;

    BCImageTrace& trace = content.traces.emplace_back();
    trace.name = trace_name;
    trace.trace = db.trace;
    trace.source = source;

    for (const auto& m : db.store.modules()) {
        trace.mappings.push_back({ m->index, m->file_index, m->start, m->end, m->name, m->path });
        if (m->index != m->file_index) continue;    // a second mapping uses the file of the first

        content.files[m->index] = make_image_file(*m, files.count(m->file_index) ? files.at(m->file_index).get() : nullptr, embed);
    }

    return content;
}

BCProject::BCProject(const std::string& path, int flags) : path_(path) {
    if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
        const std::string message = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        throw std::runtime_error("Cannot open " + path + ": " + message);
    }
    sqlite3_busy_timeout(db_, 2000);
    data_version_ = current_data_version();
}

int64_t BCProject::current_data_version() const {
    Statement version(db_, "PRAGMA data_version");
    return version.step() ? version.integer(0) : 0;
}

bool BCProject::changed_elsewhere() {
    const int64_t now = current_data_version();
    const bool changed = now != data_version_;
    data_version_ = now;
    return changed;
}

BCProject::~BCProject() {
    sqlite3_close(db_);
}

std::unique_ptr<BCProject> BCProject::create(const std::string& path, const BCDatabase& db,
        const BCProjectContent& content, const BCSaveProgress& progress) {

    namespace fs = std::filesystem;
    const fs::path target = fs::u8path(path);
    if (fs::exists(target) && detect_type(path) != BCFileType::BCPROJECT)
        throw std::runtime_error(path + " exists and is not a BoringCode project, it was not overwritten");

    // Written aside and moved into place, so that a failure leaves an older project intact
    const std::string partial = path + ".partial";
    fs::remove(fs::u8path(partial));
    try {
        BCProject project(partial, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        project.write(db, content, progress);
    } catch (...) {
        std::error_code ignored;
        fs::remove(fs::u8path(partial), ignored);
        throw;
    }
    fs::rename(fs::u8path(partial), target);

    return open(path);
}

void BCProject::replace(const BCDatabase& db, const BCProjectContent& content, const BCSaveProgress& progress) {
    namespace fs = std::filesystem;

    const std::string partial = path_ + ".partial";
    fs::remove(fs::u8path(partial));
    try {
        BCProject project(partial, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        project.write(db, content, progress);
    } catch (...) {
        std::error_code ignored;
        fs::remove(fs::u8path(partial), ignored);
        throw;
    }

    sqlite3_close(db_);
    db_ = nullptr;
    fs::rename(fs::u8path(partial), fs::u8path(path_));

    if (sqlite3_open_v2(path_.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
        throw std::runtime_error("Cannot reopen " + path_);
    sqlite3_busy_timeout(db_, 2000);
}

std::unique_ptr<BCProject> BCProject::open(const std::string& path) {
    if (detect_type(path) != BCFileType::BCPROJECT)
        throw std::runtime_error(path + " is not a BoringCode project");

    std::unique_ptr<BCProject> project(new BCProject(path, SQLITE_OPEN_READWRITE));

    Statement version(project->db_, "PRAGMA user_version");
    if (!version.step() || version.integer(0) != SCHEMA_VERSION)
        throw std::runtime_error(path + " was made by a different version of BoringCode");

    return project;
}

std::vector<std::pair<int64_t, std::string>> BCProject::traces() const {
    std::vector<std::pair<int64_t, std::string>> out;
    Statement rows(db_, "SELECT id, name FROM traces ORDER BY id");
    while (rows.step()) out.push_back({ rows.integer(0), rows.text(1) });
    return out;
}

void BCProject::write(const BCDatabase& db, const BCProjectContent& content, const BCSaveProgress& progress) {

    const BCObjectStore& store = db.store;

    // Counted in bytes to pack. A row takes about as long as packing ROW_WORK bytes
    constexpr uint64_t ROW_WORK = 4096;
    constexpr size_t STEP_SIZE = sizeof(uint64_t) + sizeof(uint32_t);
    uint64_t total = ROW_WORK * (store.syscalls().size() + store.basic_blocks().size() + store.blocks().size() + store.loops().size()) + 1;
    for (const BCImageTrace& t : content.traces) total += t.trace.size() * STEP_SIZE;
    uint64_t done = 0, reported = 0;
    auto report = [&](uint64_t now) {
        // The last bit is left for writing it to the disk
        const uint64_t permille = now * 980 / total;
        if (progress && permille > reported) progress(reported = permille);
    };
    auto row_done = [&]() { report(done += ROW_WORK); };

    execute(db_, "BEGIN");
    execute(db_, "PRAGMA application_id = " + std::to_string(BC_PROJECT_APPLICATION_ID));
    execute(db_, "PRAGMA user_version = " + std::to_string(SCHEMA_VERSION));
    execute(db_, SCHEMA);

    {
        Statement meta(db_, "INSERT INTO meta VALUES (?, ?)");
        meta.bind(std::string("hash")).bind((int64_t)db.crc_hash).run();
        meta.bind(std::string("x64")).bind((int64_t)db.x64).run();
        meta.bind(std::string("rules")).bind(content.rules).run();
        meta.bind(std::string("analysis")).bind((int64_t)content.analysis_version).run();
    }

    {
        Statement insert(db_, "INSERT INTO files VALUES (?, ?, ?, ?, ?, ?)");
        for (const auto& [id, file] : content.files) {
            insert.bind(id).bind(file.name).bind(file.path).bind(file.origin);
            if (file.has_crc) insert.bind((int64_t)file.crc);
            else insert.bind_null();
            if (file.data.empty()) insert.bind_null();
            else insert.bind(file.data);
            insert.run();
        }
    }

    {
        Statement insert(db_, "INSERT INTO syscall_defs VALUES (?, ?, ?)");
        for (const auto& [id, def] : store.syscall_defs())
            insert.bind((int64_t)id).bind((int64_t)def.sysnum).bind(def.name).run();
    }

    {
        Statement insert(db_, "INSERT INTO syscalls VALUES (?, ?, ?, ?, ?)");
        for (const auto& s : store.syscalls()) {
            std::vector<uint8_t> args, mems;
            for (const BCSyscallArg& a : s->args) {
                put(args, a.value_pre);
                put(args, a.value_post);
                put(args, a.ordinal);
                put(args, a.size);
                put(args, (uint32_t)a.mode);
            }
            for (const BCSyscallMem& m : s->mems) {
                put(mems, (uint64_t)m.addr);
                put(mems, (uint32_t)m.size);
                put(mems, (int8_t)m.ordinal);
                put(mems, (uint8_t)m.pre);
                put(mems, (uint32_t)m.mode);
                put(mems, (uint32_t)m.type);
                put(mems, (uint32_t)m.data.size());
                mems.insert(mems.end(), m.data.begin(), m.data.end());
            }
            insert.bind((int64_t)s->id.index()).bind((int64_t)s->def_id).bind((int64_t)s->gateway)
                .bind(args).bind(mems).run();
            row_done();
        }
    }

    {
        Statement insert(db_, "INSERT INTO exceptions VALUES (?, ?)");
        for (const auto& e : store.exceptions()) {
            std::vector<uint8_t> info;
            put(info, e->info);
            insert.bind((int64_t)e->id.index()).bind(info).run();
        }
    }

    {
        Statement insert(db_, "INSERT INTO objects VALUES (?, ?, ?, ?, ?, ?)");
        auto head = [&](const BCObject& o) -> Statement& {
            return insert.bind((int64_t)o.id.type()).bind((int64_t)o.id.index());
        };
        // Code is kept as a place in a module, as the module can be somewhere else in another trace
        for (const auto& b : store.basic_blocks()) {
            const BCLocation where = db.location_of(b->address);
            head(*b).bind(where.module).bind((int64_t)where.offset).bind_null().bind_null().run();
            row_done();
        }
        for (const auto& b : store.blocks()) {
            std::vector<BCObjectId> members;
            for (const BCObject* m : b->members) members.push_back(m->id);
            head(*b).bind_null().bind_null().bind(pack_ids(members)).bind_null().run();
            row_done();
        }
        for (const auto& l : store.loops()) {
            std::vector<uint8_t> iterations;
            for (const uint32_t count : l->body_iterations) put(iterations, count);
            head(*l).bind_null().bind_null().bind(pack_ids(l->raw_body)).bind(pack(iterations)).run();
            row_done();
        }
    }

    for (const BCImageTrace& t : content.traces) {
        const uint64_t steps_size = (uint64_t)t.trace.size() * STEP_SIZE;
        const std::vector<uint8_t> steps = pack_blocks(steps_size, STEP_SIZE, [&](uint64_t from, size_t size, uint8_t* out) {
            for (size_t i = (size_t)(from / STEP_SIZE), end = i + size / STEP_SIZE; i < end; i++, out += STEP_SIZE) {
                const BCTraceStep& step = t.trace.steps[i];
                const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&step);
                const uint64_t id = get_id(step).raw;
                const uint32_t iterations = loop ? loop->iterations : 0;    // 0: not a loop instance
                std::memcpy(out, &id, sizeof(id));
                std::memcpy(out + sizeof(id), &iterations, sizeof(iterations));
            }
        }, [&](uint64_t packed) { report(done + packed); });
        done += steps_size;

        std::vector<uint8_t> threads;
        for (const BCThreadSpan& span : t.trace.threads) {
            put(threads, (uint32_t)span.thread);
            put(threads, (uint64_t)span.begin);
        }

        Statement insert(db_, "INSERT INTO traces (id, name, source_path, source_size, source_crc, steps, threads) VALUES (?, ?, ?, ?, ?, ?, ?)");
        if (t.id > 0) insert.bind(t.id);
        else insert.bind_null();
        insert.bind(t.name).bind(t.source.path).bind(t.source.size).bind((int64_t)t.source.crc).bind(steps).bind(threads).run();
        const int64_t id = t.id > 0 ? t.id : sqlite3_last_insert_rowid(db_);

        Statement mapping(db_, "INSERT INTO mappings VALUES (?, ?, ?, ?, ?, ?, ?)");
        for (const BCImageMapping& m : t.mappings)
            mapping.bind(id).bind(m.module).bind(m.file).bind((int64_t)m.start).bind((int64_t)m.end)
                .bind(m.name).bind(m.path).run();
    }

    for (const auto& [id, name] : db.user_names) set_name(id, name);
    for (const auto& [location, text] : db.comments) set_comment(location, text);

    execute(db_, "COMMIT");
    if (progress) progress(1000);
}

BCProjectData BCProject::load(BCStatusViewModel& sv, int64_t trace_id) const {
    BCProjectData data;
    BCProjectImage image = read(sv, trace_id, &data.files);
    data.database = std::move(image.database);
    data.rules = std::move(image.content.rules);
    return data;
}

BCProjectImage BCProject::read_image(BCStatusViewModel& sv) const {
    return read(sv, 0, nullptr);
}

// layout 0 reads all of the project, with its modules in the canonical layout. Any other reads that
// trace only, with its modules where it had them. Then files receives the modules' files
BCProjectImage BCProject::read(BCStatusViewModel& sv, int64_t layout, BCModuleFiles* files) const {

    BCProjectImage image;
    image.database = std::make_unique<BCDatabase>();
    BCDatabase& db = *image.database;
    BCObjectStore& store = db.store;
    BCProjectContent& content = image.content;
    const bool whole = layout == 0;

    {
        Statement meta(db_, "SELECT key, value FROM meta");
        while (meta.step()) {
            const std::string key = meta.text(0);
            if (key == "hash") db.crc_hash = (uint32_t)meta.integer(1);
            else if (key == "x64") db.x64 = meta.integer(1) != 0;
            else if (key == "rules") content.rules = meta.text(1);
            else if (key == "analysis") content.analysis_version = (int)meta.integer(1);
        }
    }

    {
        Statement rows(db_, "SELECT id, name, path, origin, crc, data FROM files");
        while (rows.step()) {
            BCImageFile& f = content.files[rows.integer(0)];
            f.name = rows.text(1);
            f.path = rows.text(2);
            f.origin = rows.text(3);
            f.has_crc = !rows.is_null(4);
            f.crc = (uint32_t)rows.integer(4);
            if (!rows.is_null(5)) f.data = rows.blob(5);
        }
    }

    // The traces and where their modules were
    {
        Statement rows(db_, "SELECT id, name, source_path, source_size, source_crc FROM traces ORDER BY id");
        while (rows.step()) {
            if (!whole && rows.integer(0) != layout) continue;
            BCImageTrace& t = content.traces.emplace_back();
            t.id = rows.integer(0);
            t.name = rows.text(1);
            t.source = { rows.text(2), rows.integer(3), (uint32_t)rows.integer(4) };
        }
        if (content.traces.empty()) throw std::runtime_error(whole ? "The project holds no trace" : "The project has no such trace");
    }

    std::map<int64_t, BCImageMapping> modules;      // every module of the project, by id
    std::map<int64_t, uint64_t> sizes;
    {
        // All modules are needed, as objects of other traces are in them, but only the shown trace's are placed
        Statement rows(db_, "SELECT trace, id, file, start, end, name, path FROM mappings ORDER BY trace, id");
        while (rows.step()) {
            BCImageMapping m { rows.integer(1), rows.integer(2), (BCAddr)rows.integer(3), (BCAddr)rows.integer(4),
                rows.text(5), rows.text(6) };
            for (BCImageTrace& t : content.traces) if (t.id == rows.integer(0)) t.mappings.push_back(m);
            modules.emplace(m.module, m);
            sizes[m.module] = std::max<uint64_t>(sizes[m.module], m.end - m.start);
        }
    }

    // Where each module is for the objects. Modules this trace does not have stay out of the store
    std::map<int64_t, BCAddr> module_starts;
    for (const auto& [id, m] : modules) module_starts[id] = canonical_start(id);

    sv.setup_job("Loading modules", 1);
    {
        std::map<int64_t, BCAddr> placed;       // module -> start and end, to be inserted in the order of the ids
        std::map<int64_t, BCAddr> ends;
        if (whole) {
            for (const auto& [id, m] : modules) {
                placed[id] = canonical_start(id);
                ends[id] = canonical_start(id) + std::max<uint64_t>(sizes[id], 1);
            }
        } else {
            for (const BCImageMapping& m : content.traces[0].mappings) {
                placed[m.module] = m.start;
                ends[m.module] = m.end;
                module_starts[m.module] = m.start;
            }
        }

        std::map<int64_t, const BCModule*> inserted;
        for (const auto& [id, start] : placed) {
            const BCImageMapping& m = modules.at(id);
            const BCModule* file_of = nullptr;
            if (m.file != id) {
                auto original = inserted.find(m.file);
                if (original == inserted.end()) throw std::runtime_error("The project file is corrupted (module without its file)");
                file_of = original->second;
            }
            store.insert_module((uint32_t)id, start, ends[id], m.name, m.path, file_of);
            for (const auto& s : store.modules()) if (s->index == id) inserted[id] = s.get();

            if (!files || file_of) continue;
            auto stored = content.files.find(id);
            if (stored == content.files.end() || !stored->second.has_crc) continue;     // no file was found

            const BCImageFile& f = stored->second;
            try {
                std::shared_ptr<MappedFile> file = open_image_file(f);
                if (!file) {
                    // Any file is better than none, but the code may not be what was traced
                    std::string where;
                    for (const std::string& candidate : { f.origin, f.path })
                        if (!candidate.empty() && std::filesystem::exists(candidate)) { where = candidate; break; }
                    if (where.empty()) {
                        sv.show_error(f.path + " is missing, its code is not available");
                    } else {
                        file = std::make_shared<MappedFile>(where);
                        sv.show_error(where + " has changed since the project was saved, its code may be wrong");
                    }
                }
                if (file) (*files)[(uint32_t)id] = std::move(file);
            } catch (const std::runtime_error& e) {
                sv.show_error(e.what());
            }
        }
    }

    sv.setup_job("Loading objects", 1);
    {
        Statement rows(db_, "SELECT id, sysnum, name FROM syscall_defs");
        while (rows.step()) store.insert_syscall_def((uint32_t)rows.integer(0), (uint32_t)rows.integer(1), rows.text(2));
    }

    // Ids are handed out in order of insertion, so every kind is read back sorted by id. Blocks and
    // loops come last, as they point at the others
    auto check_id = [](BCObjectId made, int64_t stored) {
        if (made.index() != (uint32_t)stored) throw std::runtime_error("The project file is corrupted (ids have gaps)");
    };
    auto existing = [&](BCObjectId id) {
        BCObject* object = store.get(id);
        if (!object) throw std::runtime_error("The project file is corrupted (missing object)");
        return object;
    };

    {
        Statement rows(db_, "SELECT id, module, offset FROM objects WHERE type = ? ORDER BY id");
        rows.bind((int64_t)BCObjectType::BasicBlock);
        while (rows.step()) {
            BCAddr address = (BCAddr)rows.integer(2);
            if (rows.integer(1) != BCLocation::NO_MODULE) {
                auto module = module_starts.find(rows.integer(1));
                if (module == module_starts.end()) throw std::runtime_error("The project file is corrupted (missing module)");
                address += module->second;
            }
            check_id(store.insert_basic_block("", address).id, rows.integer(0));
        }
    }

    {
        Statement rows(db_, "SELECT id, def_id, gateway, args, mems FROM syscalls ORDER BY id");
        while (rows.step()) {
            std::vector<BCSyscallArg> args;
            const std::vector<uint8_t> arg_bytes = rows.blob(3), mem_bytes = rows.blob(4);
            for (Reader r { arg_bytes }; !r.done();) {
                BCSyscallArg a;
                a.value_pre = r.get<uint64_t>();
                a.value_post = r.get<uint64_t>();
                a.ordinal = r.get<int8_t>();
                a.size = r.get<uint8_t>();
                a.mode = (bc_syscall_arg_mode_t)r.get<uint32_t>();
                args.push_back(a);
            }

            std::vector<BCSyscallMem> mems;
            for (Reader r { mem_bytes }; !r.done();) {
                BCSyscallMem m;
                m.addr = r.get<uint64_t>();
                m.size = r.get<uint32_t>();
                m.ordinal = r.get<int8_t>();
                m.pre = r.get<uint8_t>() != 0;
                m.mode = (bc_syscall_arg_mode_t)r.get<uint32_t>();
                m.type = (bc_syscall_mem_type_t)r.get<uint32_t>();
                const uint32_t size = r.get<uint32_t>();
                const uint8_t* bytes = r.take(size);
                m.data.assign(bytes, bytes + size);
                mems.push_back(std::move(m));
            }

            check_id(store.insert_syscall_instance((uint32_t)rows.integer(1),
                (bc_syscall_gateway_t)rows.integer(2), args, std::move(mems)).id, rows.integer(0));
        }
    }

    {
        Statement rows(db_, "SELECT id, info FROM exceptions ORDER BY id");
        while (rows.step()) {
            const std::vector<uint8_t> bytes = rows.blob(1);
            Reader r { bytes };
            check_id(store.insert_exception(r.get<bc_exception_trace_t>()).id, rows.integer(0));
        }
    }

    {
        Statement rows(db_, "SELECT id, members FROM objects WHERE type = ? ORDER BY id");
        rows.bind((int64_t)BCObjectType::Block);
        while (rows.step()) {
            std::vector<BCObject*> members;
            for (const BCObjectId id : unpack_ids(rows.blob(1))) members.push_back(existing(id));
            if (members.empty()) throw std::runtime_error("The project file is corrupted (empty block)");
            check_id(store.insert_block("", members).id, rows.integer(0));
        }
    }

    {
        Statement rows(db_, "SELECT id, members, iterations FROM objects WHERE type = ? ORDER BY id");
        rows.bind((int64_t)BCObjectType::Loop);
        while (rows.step()) {
            const std::vector<BCObjectId> body = unpack_ids(rows.blob(1));
            if (body.empty()) throw std::runtime_error("The project file is corrupted (empty loop)");
            const std::vector<uint8_t> counts = unpack(rows.blob(2));
            Reader iterations { counts };
            std::vector<BCStep> steps;
            for (const BCObjectId id : body) {
                existing(id);
                steps.push_back({ id, iterations.get<uint32_t>() });
            }
            // Loops that came to have the same body are kept apart
            check_id(store.insert_loop_unique("", steps.data(), steps.data() + steps.size()).id, rows.integer(0));
        }
    }

    sv.setup_job("Loading the trace", 1);
    for (BCImageTrace& t : content.traces) {
        {
            Statement rows(db_, "SELECT steps, threads FROM traces WHERE id = ?");
            rows.bind(t.id);
            if (!rows.step()) throw std::runtime_error("The project holds no trace");

            const std::vector<uint8_t> bytes = unpack(rows.blob(0));
            t.trace.steps.reserve(bytes.size() / (sizeof(uint64_t) + sizeof(uint32_t)));
            for (Reader r { bytes }; !r.done();) {
                const BCObjectId id(r.get<uint64_t>());
                const uint32_t iterations = r.get<uint32_t>();
                existing(id);
                if (iterations) t.trace.push_loop(id, iterations);
                else t.trace.push_object(id);
            }
            const std::vector<uint8_t> spans = rows.blob(1);
            for (Reader r { spans }; !r.done();) {
                const uint32_t thread = r.get<uint32_t>();
                const uint64_t begin = r.get<uint64_t>();
                const bool in_order = t.trace.threads.empty() ? begin == 0 : begin > t.trace.threads.back().begin;
                if (!in_order || begin >= t.trace.size()) throw std::runtime_error("The project file is corrupted (bad threads)");
                t.trace.threads.push_back({ (thread_counter_t)thread, (size_t)begin });
            }
            if (t.trace.threads.empty() && t.trace.size()) throw std::runtime_error("The project file is corrupted (no threads)");
        }
    }
    if (!whole) {
        db.apply_trace(std::move(content.traces[0].trace));
        content.traces.clear();     // the view holds the trace
    }

    {
        Statement rows(db_, "SELECT object, name FROM names");
        while (rows.step()) db.user_names[BCObjectId((uint64_t)rows.integer(0))] = rows.text(1);
    }
    {
        Statement rows(db_, "SELECT module, offset, text FROM comments");
        while (rows.step()) db.comments[{ rows.integer(0), (uint64_t)rows.integer(1) }] = rows.text(2);
    }

    return image;
}

void BCProject::copy_to(const std::string& target_path) const {
    namespace fs = std::filesystem;
    const fs::path target = fs::u8path(target_path);

    std::error_code ignored;
    if (fs::exists(target, ignored)) {
        if (detect_type(target_path) != BCFileType::BCPROJECT)
            throw std::runtime_error(target_path + " exists and is not a BoringCode project, it was not overwritten");
        if (fs::equivalent(target, fs::u8path(path_), ignored)) return;
    }

    const std::string partial = target_path + ".partial";
    fs::remove(fs::u8path(partial), ignored);

    std::string quoted;
    for (const char c : partial) quoted += c == '\'' ? std::string("''") : std::string(1, c);
    try {
        execute(db_, "VACUUM INTO '" + quoted + "'");
    } catch (...) {
        fs::remove(fs::u8path(partial), ignored);
        throw;
    }
    fs::rename(fs::u8path(partial), target);
}

std::vector<BCFileEntry> BCProject::file_entries() const {
    std::vector<BCFileEntry> out;
    Statement rows(db_, "SELECT id, name, path, crc, length(data), origin FROM files ORDER BY id");
    while (rows.step()) {
        BCFileEntry entry;
        entry.id = rows.integer(0);
        entry.name = rows.text(1);
        entry.path = rows.text(2);
        const std::string origin = rows.text(5);
        entry.main = out.empty();
        entry.system = is_system_module(BCModule(0, 0, entry.name, entry.path));
        entry.embedded = !rows.is_null(4) && rows.integer(4) > 0;
        const bool has_crc = !rows.is_null(3);
        const std::string again = has_crc ? find_again(origin, entry.path, (uint32_t)rows.integer(3)) : std::string();
        const bool found = !again.empty();

        entry.readable = entry.embedded || found;
        entry.locked = entry.embedded && !found;
        entry.packed_size = 0;
        if (entry.embedded) {
            entry.packed_size = (uint64_t)rows.integer(4);
        } else if (found) {
            try {
                const MappedFile file(again);
                entry.packed_size = pack(file.data(), file.size()).size();
            } catch (const std::runtime_error&) {
                entry.readable = false;
            }
        }
        out.push_back(entry);
    }
    return out;
}

std::vector<std::string> BCProject::set_embedded(const std::set<int64_t>& ids) {
    std::vector<std::string> problems;
    bool removed = false;

    struct Row { int64_t id; std::string name, path, origin; bool has_crc; uint32_t crc; bool embedded; };
    std::vector<Row> files;
    {
        Statement rows(db_, "SELECT id, name, path, origin, crc, length(data) FROM files ORDER BY id");
        while (rows.step())
            files.push_back({ rows.integer(0), rows.text(1), rows.text(2), rows.text(3), !rows.is_null(4), (uint32_t)rows.integer(4),
                !rows.is_null(5) && rows.integer(5) > 0 });
    }

    execute(db_, "BEGIN");
    try {
        for (const Row& f : files) {
            const bool wanted = ids.count(f.id) != 0;
            if (wanted == f.embedded) continue;

            const std::string again = f.has_crc ? find_again(f.origin, f.path, f.crc) : std::string();
            if (again.empty()) {
                problems.push_back(f.name);
                continue;
            }

            Statement update(db_, "UPDATE files SET data = ? WHERE id = ?");
            if (wanted) {
                const MappedFile file(again);
                update.bind(pack(file.data(), file.size()));
            } else {
                update.bind_null();
                removed = true;
            }
            update.bind(f.id).run();
        }
    } catch (...) {
        execute(db_, "ROLLBACK");
        throw;
    }
    execute(db_, "COMMIT");

    if (removed) execute(db_, "VACUUM");
    return problems;
}

std::vector<BCTraceInfo> BCProject::trace_infos() const {
    std::vector<BCTraceInfo> out;
    Statement rows(db_, "SELECT id, name, source_path, source_size, source_crc FROM traces ORDER BY id");
    while (rows.step())
        out.push_back({ rows.integer(0), rows.text(1), { rows.text(2), rows.integer(3), (uint32_t)rows.integer(4) } });
    return out;
}

int BCProject::analysis_version() const {
    Statement rows(db_, "SELECT value FROM meta WHERE key = 'analysis'");
    return rows.step() ? (int)rows.integer(0) : 0;
}

void BCProject::set_name(BCObjectId id, const std::string& name) {
    Statement(db_, "INSERT OR REPLACE INTO names VALUES (?, ?)").bind((int64_t)id.raw).bind(name).run();
}

void BCProject::set_comment(BCLocation location, const std::string& text) {
    if (text.empty()) {
        Statement(db_, "DELETE FROM comments WHERE module = ? AND offset = ?")
            .bind(location.module).bind((int64_t)location.offset).run();
    } else {
        Statement(db_, "INSERT OR REPLACE INTO comments VALUES (?, ?, ?)")
            .bind(location.module).bind((int64_t)location.offset).bind(text).run();
    }
}
