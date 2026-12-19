#pragma once

#include "model/database.hpp"
#include <string>
#include <unordered_map>
#include <vector>

const int MAX_LOOP_SIZE         = 25;
const int MIN_LOOP_THRESHOLD    = 15;

// A trace as read from the file, before blocks and loops are found
struct BCParsedTrace {
    BCDatabase db;
    std::vector<BCObjectId> steps;      // grouped by thread
    std::vector<BCThreadSpan> threads;
};

BCParsedTrace parse_trace(const std::string& path, BCStatusViewModel& sv);
BCDatabase load_database(const std::string& path, BCStatusViewModel& sv);

// An object, and the one that always follows it. Chains of those become blocks
using BCGlue = std::unordered_map<BCObjectId, BCObjectId>;
BCGlue find_glue(BCDatabase& db, const std::vector<BCObjectId>& flat, const std::vector<BCThreadSpan>& threads,
    BCStatusViewModel& sv);

// Replaces repeating runs of steps with loops, which are shared with the ones the database has
BCTrace deloop(BCDatabase& db, BCTrace t, BCStatusViewModel& sv);
