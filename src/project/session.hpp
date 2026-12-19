#pragma once

#include "model/database.hpp"
#include "loader/loader.hpp"
#include "binary/provider.hpp"
#include "analysis/featured.hpp"
#include "analysis/rules.hpp"
#include "analysis/simplify/simplifier.hpp"
#include "model/view.hpp"
#include "binary/direct.hpp"
#include "project/project.hpp"
#include "project/merge.hpp"
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <any>
#include <sstream>
#include <stdexcept>

class Session {
private:
    std::map<std::string, std::any> data;

    // Kept for saving the loaded trace as a project
    BCModuleFiles module_files;
    std::string own_rules;
    std::string trace_name;
    std::string trace_path;     // empty for a project
public:

    std::unique_ptr<BCDatabase> database;
    BCTraceViewModel* trace_view = nullptr;
    BCDetailsViewModel* details_view = nullptr;
    BCStatusViewModel* status_view = nullptr;

    std::unique_ptr<BCCodeProviderRegistry> provider_registry;
    std::vector<BCFeaturedEntry> featured;
    std::unique_ptr<BCProject> project;     // null while working on a bare trace
    int64_t trace_id = 0;                   // of the trace of the project that is shown

    uint32_t checksum;

    template<typename T>
    void set(const std::string& key, T value) {
        data[key] = value;
    }
    
    template<typename T>
    T& get(const std::string& key) {
        auto it = data.find(key);
        if (it != data.end()) {
            return std::any_cast<T&>(it->second);
        }
        throw std::runtime_error("Key not found: " + key);
    }

    template<typename T>
    const T& get(const std::string& key) const {
        auto it = data.find(key);
        if (it != data.end()) {
            return std::any_cast<const T&>(it->second);
        }
        throw std::runtime_error("Key not found " + key);
    }
    
    bool has(const std::string& key) const {
        return data.find(key) != data.end();
    }

    void load_trace(const std::string& path, BCStatusViewModel* model = nullptr) {

        BCStatusViewModel& sv = model ? *model : *status_view;

        auto db = std::make_unique<BCDatabase>(load_database(path, sv));
        BCModuleFiles files;
        auto registry = std::make_unique<BCCodeProviderRegistry>(resolve_modules(path, *db, sv, &files));

        std::string rules;
        std::ifstream file(path + ".rules");
        if (file) {
            std::stringstream text;
            text << file.rdbuf();
            rules = text.str();
        }

        adopt(std::move(db), std::move(registry), std::move(files), std::move(rules), path + ".rules", sv);
        trace_name = std::filesystem::u8path(path).filename().u8string();
        trace_path = path;
        project.reset();
    }

    void open_project(const std::string& path, BCStatusViewModel* model = nullptr, int64_t trace = 0) {

        BCStatusViewModel& sv = model ? *model : *status_view;

        std::unique_ptr<BCProject> opened = BCProject::open(path);
        const auto traces = opened->traces();
        if (traces.empty()) throw std::runtime_error("The project holds no trace");

        show_project_trace(*opened, trace ? trace : traces.front().first, sv);
        project = std::move(opened);
        trace_path.clear();
    }

    void select_trace(int64_t id, BCStatusViewModel* model = nullptr) {
        if (!project) throw std::runtime_error("There is no project");
        show_project_trace(*project, id, model ? *model : *status_view);
    }

    BCImportStats add_trace(const std::string& path, BCStatusViewModel* model = nullptr) {
        if (!project) throw std::runtime_error("Save the trace as a project first");

        BCStatusViewModel& sv = model ? *model : *status_view;
        BCImportStats stats = import_trace(*project, path, sv);
        show_project_trace(*project, stats.trace_id, sv);
        return stats;
    }

    // From here on the session works on the project: later names and comments are written to it at once
    void save_project(const std::string& path) {
        if (!database) throw std::runtime_error("Nothing is loaded");
        
        BCTraceSource source;
        if (!trace_path.empty()) {
            source = fingerprint_of(trace_path);
        } else if (project) {
            for (const BCTraceInfo& info : project->trace_infos()) if (info.id == trace_id) source = info.source;
        }

        project = BCProject::create(path, *database,
            make_content(trace_name, *database, own_rules, module_files, source, true));
        trace_id = project->traces().front().first;
    }

    void take(Session&& loaded) {
        database = std::move(loaded.database);
        provider_registry = std::move(loaded.provider_registry);
        featured = std::move(loaded.featured);
        project = std::move(loaded.project);
        module_files = std::move(loaded.module_files);
        own_rules = std::move(loaded.own_rules);
        trace_name = std::move(loaded.trace_name);
        trace_path = std::move(loaded.trace_path);
        trace_id = loaded.trace_id;
        checksum = loaded.checksum;
    }

    // False if the name is empty or already taken
    bool rename(BCObjectId id, const std::string& name) {
        if (!database->rename_by_user(id, name)) return false;
        
        auto it = database->user_names.find(id);
        if (project && it != database->user_names.end()) project->set_name(id, it->second);
        return true;
    }

    // Empty text removes the comment
    void set_comment(BCAddr address, const std::string& text) {
        database->set_comment(address, text);
        if (project) project->set_comment(database->location_of(address), text);
    }

private:
    void show_project_trace(BCProject& from, int64_t id, BCStatusViewModel& sv) {
        BCProjectData stored = from.load(sv, id);

        stored.database->apply_prevs_nexts(sv);
        stored.database->find_hot_cold_blocks(sv);

        auto registry = std::make_unique<BCCodeProviderRegistry>();
        for (const auto& module : stored.database->store.modules()) {
            auto file = stored.files.find(module->file_index);
            if (file != stored.files.end()) register_module(*registry, *module, file->second);
        }

        adopt(std::move(stored.database), std::move(registry), std::move(stored.files), std::move(stored.rules),
            from.path() + " (rules)", sv);
        trace_id = id;
    }

    // What a trace and a project have in common once the database is built
    void adopt(std::unique_ptr<BCDatabase> db, std::unique_ptr<BCCodeProviderRegistry> registry,
            BCModuleFiles files, std::string rules_text, const std::string& rules_source, BCStatusViewModel& sv) {

        resolve_cross_module_symbols(*db, *registry, sv);

        // The built-in rules, plus the trace's own
        BCRuleSet rules;
        std::string errors;
        rules.parse(builtin_rules(), "builtin.rules", errors);
        if (!rules_text.empty()) rules.parse(rules_text, rules_source, errors);
        if (!errors.empty()) sv.show_error(errors);

        BCFeaturedOptions options;
        options.rules = &rules;
        if (analysis_available()) options.accesses = find_accesses;
        else if (rules.needs_accesses())
            sv.show_error("The rules use read or write, which need a BoringCode built with Triton");

        featured = compute_featured(*db, registry.get(), sv, options);

        const auto names = db->user_names;
        for (const auto& [id, name] : names) db->apply_user_name(id, name);

        database = std::move(db);
        provider_registry = std::move(registry);
        module_files = std::move(files);
        own_rules = std::move(rules_text);
        checksum = database->crc_hash;
    }

};
