#pragma once

#include "model/database.hpp"
#include <string>

const int MAX_LOOP_SIZE         = 25;
const int MIN_LOOP_THRESHOLD    = 15;

BCDatabase load_database(const std::string& path, BCStatusViewModel& sv);
