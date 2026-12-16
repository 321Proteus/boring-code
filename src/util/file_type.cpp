#include "util/file_type.hpp"
#include <cstring>
#include <fstream>

BCFileType detect_type(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return BCFileType::UNKNOWN;

    unsigned char h[72] = {};
    f.read(reinterpret_cast<char*>(h), sizeof(h));

    if (f.gcount() == sizeof(h) && std::memcmp(h, "SQLite format 3", 16) == 0) {
        const unsigned id = (unsigned)h[68] << 24 | h[69] << 16 | h[70] << 8 | h[71];
        return id == BC_PROJECT_APPLICATION_ID ? BCFileType::BCPROJECT : BCFileType::UNKNOWN;
    }

    if (h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F')
        return BCFileType::ELF;
    if (h[0] == 'M' && h[1] == 'Z')
        return BCFileType::PE;
    if (h[0] == 'B' && h[1] == 'C' && h[3] == 'T')
        return BCFileType::BCTRACE;

    return BCFileType::UNKNOWN;
}
