#include "util/hash.hpp"

#include <cstdio>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <zlib.h>

unsigned long calculate_file_crc32(const std::string& filename) {

    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        fprintf(stderr, "Failed to open %s\n", filename.c_str());
        return 0;
    }
    uLong crc = crc32(0L, Z_NULL, 0);

    const size_t buf_size = 65536;
    std::vector<char> buffer(buf_size);

    while (file.read(buffer.data(), buf_size) || file.gcount() > 0) {
        std::streamsize bytes_read = file.gcount();
        crc = crc32(crc, reinterpret_cast<const Bytef*>(buffer.data()), static_cast<uInt>(bytes_read));
    }

    file.close();
    return crc;
}