#pragma once

#include "binary/direct.hpp"
#include "model/database.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct sqlite3;

struct BCProjectData {
    std::unique_ptr<BCDatabase> database;   // with user_names and comments, names not yet applied
    std::string rules;                      // the trace's own rules, empty if it had none
    BCModuleFiles files;
};

// A BoringCode project is a SQLite database holding the trace's objects, the traced modules and
// analyst input. Failures throw std::runtime_error
class BCProject {
public:
    // Writes a new project, replacing a project (but no other file) that is already at path. The trace
    // file at source_path is kept in it, or the one of previous if the file is gone
    static std::unique_ptr<BCProject> create(const std::string& path, const std::string& trace_name,
        const BCDatabase& db, const std::string& rules, const BCModuleFiles& files,
        const std::string& source_path, const BCProject* previous = nullptr);
    static std::unique_ptr<BCProject> open(const std::string& path);

    ~BCProject();
    BCProject(const BCProject&) = delete;
    BCProject& operator=(const BCProject&) = delete;

    // Only the stored state. Successor maps, usage counts and symbols are left to the caller
    BCProjectData load(BCStatusViewModel& sv, int trace_id = 1) const;   // ids start at 1

    // Both are on disk when they return
    void set_name(BCObjectId id, const std::string& name);
    void set_comment(BCLocation location, const std::string& text);   // empty text removes it

    // The raw trace of the first trace as stored (zlib packed when packed is set). False if there is none
    bool copy_source(std::vector<uint8_t>& out, bool& packed) const;

    const std::string& path() const { return path_; }

private:
    BCProject(const std::string& path, int flags);
    void write(const std::string& trace_name, const BCDatabase& db, const std::string& rules,
        const BCModuleFiles& files, const std::string& source_path, const BCProject* previous);

    sqlite3* db_ = nullptr;
    std::string path_;
};
