#pragma once

#include "binary/direct.hpp"
#include "model/database.hpp"
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct sqlite3;

// A file the project's modules come from. Kept once, however many traces and mappings use it. Its id
// is the id of the module of its first mapping
struct BCImageFile {
    std::string name;
    std::string path;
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

struct BCImageTrace {
    int64_t id = 0;             // 0 until it is written
    std::string name;
    std::vector<uint8_t> source;    // the raw trace file, packed unless the tracer already compressed it
    bool packed = false;
    BCTrace trace;              // empty in a view of a project, see BCProjectData
    std::vector<BCImageMapping> mappings;
};

// What a project holds besides what is in the BCDatabase
struct BCProjectContent {
    std::string rules;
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

// The file of a module, for the project. file is null if it was not found
BCImageFile make_image_file(const BCModule& module, const MappedFile* file);

class BCProject;

// The trace file as it is kept in a project. Taken from previous if the file is gone
void read_trace_source(const std::string& path, const BCProject* previous, std::vector<uint8_t>& out, bool& packed);

// Content for a project of one trace that was loaded from a file, or opened from previous
BCProjectContent make_content(const std::string& trace_name, const BCDatabase& db, const std::string& rules,
    const BCModuleFiles& files, const std::string& source_path, const BCProject* previous);

// A BoringCode project is a SQLite database holding the objects of its traces, the traced modules and
// analyst input. Failures throw std::runtime_error
class BCProject {
public:
    // Writes a new project, replacing a project (but no other file) that is already at path
    static std::unique_ptr<BCProject> create(const std::string& path, const BCDatabase& db,
        const BCProjectContent& content);
    static std::unique_ptr<BCProject> open(const std::string& path);

    ~BCProject();
    BCProject(const BCProject&) = delete;
    BCProject& operator=(const BCProject&) = delete;

    // The traces by id
    std::vector<std::pair<int64_t, std::string>> traces() const;

    // One trace with its modules where it had them. Only the stored state: successor maps, usage counts
    // and symbols are left to the caller
    BCProjectData load(BCStatusViewModel& sv, int64_t trace_id = 1) const;

    // All of it, to change it
    BCProjectImage read_image(BCStatusViewModel& sv) const;
    // Writes the image over the project, which stays open
    void replace(const BCDatabase& db, const BCProjectContent& content);

    // The raw trace of the first trace as stored (zlib packed when packed is set). False if there is none
    bool copy_source(std::vector<uint8_t>& out, bool& packed) const;

    // Both are on disk when they return
    void set_name(BCObjectId id, const std::string& name);
    void set_comment(BCLocation location, const std::string& text);   // empty text removes it

    const std::string& path() const { return path_; }

private:
    BCProject(const std::string& path, int flags);
    void write(const BCDatabase& db, const BCProjectContent& content);
    BCProjectImage read(BCStatusViewModel& sv, int64_t layout, BCModuleFiles* files) const;

    sqlite3* db_ = nullptr;
    std::string path_;
};
