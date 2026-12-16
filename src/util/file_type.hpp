#pragma once

#include <string>

enum class BCFileType {
    ELF, PE, BCTRACE, UNKNOWN
};

BCFileType detect_type(const std::string& path);
