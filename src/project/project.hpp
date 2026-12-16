#pragma once

#include "binary/direct.hpp"
#include "model/database.hpp"
#include <memory>
#include <string>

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
    // Writes a new project, replacing a project (but no other file) that is already at path
    static std::unique_ptr<BCProject> create(const std::string& path, const std::string& trace_name,
        const BCDatabase& db, const std::string& rules, const BCModuleFiles& files);
    static std::unique_ptr<BCProject> open(const std::string& path);

    ~BCProject();
    BCProject(const BCProject&) = delete;
    BCProject& operator=(const BCProject&) = delete;

    // Only the stored state. Successor maps, usage counts and symbols are left to the caller
    BCProjectData load(BCStatusViewModel& sv) const;

    // Both are on disk when they return
    void set_name(BCObjectId id, const std::string& name);
    void set_comment(BCLocation location, const std::string& text);   // empty text removes it

    const std::string& path() const { return path_; }

private:
    BCProject(const std::string& path, int flags);
    void write(const std::string& trace_name, const BCDatabase& db, const std::string& rules,
        const BCModuleFiles& files);

    sqlite3* db_ = nullptr;
    std::string path_;
};
