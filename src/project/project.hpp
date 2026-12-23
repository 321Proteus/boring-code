#pragma once

#include "binary/direct.hpp"
#include "model/database.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct sqlite3;

// Bumped when the block, loop etc. processing is updated
constexpr int BC_ANALYSIS_VERSION = 1;


// A file the project's modules come from. Kept once, however many traces and mappings use it. Its id
// is the id of the module of its first mapping
struct BCImageFile {
    std::string name;
    std::string path;
    std::string origin;         // where the file was read from when the trace was analysed, if it was not at path
    bool has_crc = false;       // false if the file was not found when the trace was loaded
    uint32_t crc = 0;
    std::vector<uint8_t> data;  // zlib packed copy, empty if the file is only referenced
};

// Where a module was in one trace. Module ids are the project's, the same module has the same id in every trace
struct BCImageMapping {
    int64_t module;
    int64_t file;
    BCAddr start;
    BCAddr end;
    std::string name;
    std::string path;
};

// The trace file a trace came from. Only noted down, to tell whether a file is the one a project was made from
struct BCTraceSource {
    std::string path;
    int64_t size = 0;
    uint32_t crc = 0;
};

BCTraceSource fingerprint_of(const std::string& path);     // size and crc are 0 if the file cannot be read

struct BCImageTrace {
    int64_t id = 0;             // 0 until it is written
    std::string name;
    BCTraceSource source;
    BCTrace trace;              // empty in a view of a project, see BCProjectData
    std::vector<BCImageMapping> mappings;
};

// What a project holds besides what is in the BCDatabase
struct BCProjectContent {
    std::string rules;
    int analysis_version = BC_ANALYSIS_VERSION;
    std::map<int64_t, BCImageFile> files;
    std::vector<BCImageTrace> traces;
};

// Everything in a project at once. Code is in a canonical layout: every module sits at an address of its own
// that is the same for all traces, so a basic block has one address however often it was traced
struct BCProjectImage {
    std::unique_ptr<BCDatabase> database;
    BCProjectContent content;
};

// One trace of a project. Modules sit where that trace had them
struct BCProjectData {
    std::unique_ptr<BCDatabase> database;   // with user_names and comments, names not yet applied
    std::string rules;                      // the project's rules, empty if it had none
    BCModuleFiles files;
};

// Where a module is in the canonical layout, and where code goes that is not in a module of the trace being looked at
inline BCAddr canonical_start(int64_t module) { return 0xF000000000000000ull + ((uint64_t)module << 32); }

// The file of a module, for the project. file is null if it was not found. The file is kept in the project
// if it could not be found again, and also if embed is set and it is not a system library
BCImageFile make_image_file(const BCModule& module, const MappedFile* file, bool embed);

// The bytes of a module file of a project: the copy it holds, or the file on disk if that is still the one the
// project was made with. Null if neither is available. Throws if the held copy is corrupted
std::shared_ptr<MappedFile> open_image_file(const BCImageFile& file);

// A module file of a project and whether the project holds it
struct BCFileEntry {
    int64_t id;
    std::string name;
    std::string path;
    bool main;              // the program itself
    bool system;            // a system library or the tracer's
    bool embedded;
    bool readable;          // is embedded, or can be read from its path to be
    bool locked;            // is embedded and cannot be found again, so that it must stay
    uint64_t packed_size;   // what it takes in the project, 0 if it is not readable
};

class BCProject;

// Told how much of a project is written, in thousandths. Called on the thread that saves
using BCSaveProgress = std::function<void(uint64_t)>;

// Content for a project of one trace that was loaded from a file
BCProjectContent make_content(const std::string& trace_name, const BCDatabase& db, const std::string& rules,
    const BCModuleFiles& files, const BCTraceSource& source, bool embed);

struct BCTraceInfo {
    int64_t id;
    std::string name;
    BCTraceSource source;
};

// A BoringCode project is a SQLite database holding the objects of its traces, the traced modules and
// analyst input. Failures throw std::runtime_error
class BCProject {
public:
    // Writes a new project, replacing a project (but no other file) that is already at path
    static std::unique_ptr<BCProject> create(const std::string& path, const BCDatabase& db,
        const BCProjectContent& content, const BCSaveProgress& progress = {});
    static std::unique_ptr<BCProject> open(const std::string& path);

    ~BCProject();
    BCProject(const BCProject&) = delete;
    BCProject& operator=(const BCProject&) = delete;

    // The traces by id
    std::vector<std::pair<int64_t, std::string>> traces() const;
    std::vector<BCTraceInfo> trace_infos() const;
    // The version of the analysis the project was made with, see BC_ANALYSIS_VERSION
    int analysis_version() const;

    // One trace with its modules where it had them. Only the stored state: successor maps, usage counts
    // and symbols are left to the caller
    BCProjectData load(BCStatusViewModel& sv, int64_t trace_id = 1) const;

    // The module files, for choosing which ones the project should hold. Reads the files that are not embedded, to measure them
    std::vector<BCFileEntry> file_entries() const;
    // Makes the project hold the files in ids and no other. A file that cannot be read stays as it was, and so does
    // an embedded one that could not be found again. The names of those are returned
    std::vector<std::string> set_embedded(const std::set<int64_t>& ids);

    // All of it, to change it
    BCProjectImage read_image(BCStatusViewModel& sv) const;
    // Writes the image over the project, which stays open
    void replace(const BCDatabase& db, const BCProjectContent& content, const BCSaveProgress& progress = {});

    // Writes all of the project to another file, which is replaced if it is a project
    void copy_to(const std::string& target) const;

    // Both are on disk when they return
    void set_name(BCObjectId id, const std::string& name);
    void set_comment(BCLocation location, const std::string& text);   // empty text removes it

    // Whether another program (or connection) has written to the project since this was last asked, or since it
    // was opened. Writes through this object do not count
    bool changed_elsewhere();

    const std::string& path() const { return path_; }

private:
    BCProject(const std::string& path, int flags);
    void write(const BCDatabase& db, const BCProjectContent& content, const BCSaveProgress& progress);
    BCProjectImage read(BCStatusViewModel& sv, int64_t layout, BCModuleFiles* files) const;

    int64_t current_data_version() const;

    sqlite3* db_ = nullptr;
    std::string path_;
    int64_t data_version_ = 0;
};
