#pragma once

#include "project/session.hpp"
#include "analysis/lookup.hpp"
#include <nlohmann/json.hpp>
#include <functional>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

// A Model Context Protocol server over a project. It takes one JSON-RPC message at a time and has
// no idea where they come from. The project is opened when a tool first needs it
class BCMcpServer {
public:
    using Json = nlohmann::json;

    // writable lets the agent rename objects and comment addresses. Both go to the project at once
    BCMcpServer(const std::string& project_path, bool writable);
    ~BCMcpServer();

    // The answer to a message, empty if it needs none
    std::string handle(const std::string& message);

    // What went wrong while opening or analysing, to be told to the agent
    const std::vector<std::string>& warnings() const { return warnings_; }

private:
    struct Tool {
        std::string name;
        std::string description;
        Json schema;
        bool writes = false;
        std::function<Json(const Json&)> run;
    };

    class Status;

    Json respond(const Json& request);
    Json call_tool(const Json& params);
    void add_tools();
    void add(const std::string& name, const std::string& description, Json properties, std::vector<std::string> required,
        std::function<Json(const Json&)> run, bool writes = false);

    void open();
    void use_trace(const Json& args);
    BCObject* object_from(const Json& args, const char* key = "object");
    Json describe(const BCObject& object) const;
    Json location_of(BCAddr address) const;
    Json first_warnings() const;

    std::string project_path_;
    bool writable_;
    std::unique_ptr<Status> status_;
    Session session_;
    bool opened_ = false;
    std::unique_ptr<BCAddressIndex> index_;         // of the shown trace
    // The blocks and loops each object is part of, in the shown trace
    std::unique_ptr<std::unordered_map<uint64_t, std::vector<BCObjectId>>> parents_;
    const std::vector<BCObjectId>& parents_of(BCObjectId id);
    std::string module_of(const BCObject* object) const;
    std::vector<std::string> warnings_;
    std::vector<Tool> tools_;
};
