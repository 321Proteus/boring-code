#pragma once

#include <string>

enum class BCFileType {
    ELF, PE, BCTRACE, BCPROJECT, UNKNOWN
};

// SQLite application_id of a project file
constexpr unsigned BC_PROJECT_APPLICATION_ID = 0x4243504A;  // "BCPJ"

BCFileType detect_type(const std::string& path);
