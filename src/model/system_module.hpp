#pragma once

#include "model/object.hpp"
#include <cctype>
#include <string>

// Windows or Linux system libraries, and the tracer's own modules
inline bool is_system_module(const BCModule& module) {
    std::string path = module.path;
    for (char& c : path) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);

    if (path.size() > 1 && path[1] == ':') path.erase(0, 2);
    for (const char* directory : { "/windows/", "/usr/lib/", "/usr/lib64/", "/lib/", "/lib64/", "[vdso]" }) {
        if (path.rfind(directory, 0) == 0) return true;
    }

    for (const char* tracer : { "boringtool", "dynamorio", "/drmemory/", "/drio/" })
        if (path.find(tracer) != std::string::npos) return true;
    return false;
}
