#pragma once

#include "model/database.hpp"
#include "loader/loader.hpp"
#include "binary/provider.hpp"
#include "analysis/featured.hpp"
#include "analysis/rules.hpp"
#include "analysis/simplify/simplifier.hpp"
#include "model/view.hpp"
#include "binary/direct.hpp"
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
public:

    std::unique_ptr<BCDatabase> database;
    BCTraceViewModel* trace_view = nullptr;
    BCDetailsViewModel* details_view = nullptr;
    BCStatusViewModel* status_view = nullptr;

    std::unique_ptr<BCCodeProviderRegistry> provider_registry;
    std::vector<BCFeaturedEntry> featured;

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

        database = std::make_unique<BCDatabase>(load_database(path, sv));
        this->checksum = database->crc_hash;
        provider_registry = std::make_unique<BCCodeProviderRegistry>(resolve_modules(path, *database, sv));
        resolve_cross_module_symbols(*database, *provider_registry, sv);

        BCRuleSet rules;
        load_rules(rules, path, sv);
        BCFeaturedOptions options;
        options.rules = &rules;
        if (analysis_available()) options.accesses = find_accesses;
        else if (rules.needs_accesses())
            sv.show_error("The rules use read or write, which need a BoringCode built with Triton");

        featured = compute_featured(*database, provider_registry.get(), sv, options);
        
    }

private:
    // The built-in rules, plus the ones in <trace path>.rules if there is such a file
    static void load_rules(BCRuleSet& rules, const std::string& trace_path, BCStatusViewModel& sv) {
        std::string errors;
        rules.parse(builtin_rules(), "builtin.rules", errors);

        const std::string own = trace_path + ".rules";
        std::ifstream file(own);
        if (file) {
            std::stringstream text;
            text << file.rdbuf();
            rules.parse(text.str(), own, errors);
        }
        if (!errors.empty()) sv.show_error(errors);
    }

};
