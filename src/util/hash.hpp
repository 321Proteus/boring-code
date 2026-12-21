#pragma once

#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <functional>
#include <string>

const uint64_t MOD = (1ULL << 61) - 1;

inline uint64_t modm(uint64_t a) {
    a = (a >> 61) + (a & MOD);
    if (a >= MOD) a -= MOD;
    return a;
}

struct BCIntHash {
    size_t operator()(uint64_t key) const noexcept {
#ifdef _MSC_VER
        key *= 0x9E3779B97F4A7C15ull;
        return (size_t)(key ^ (key >> 32));
#else
        return std::hash<uint64_t>{}(key);
#endif
    }
};

template <typename Iterator>
uint64_t hash_window(Iterator begin, Iterator end) {
    uint64_t h = 0;
    for (Iterator i=begin;i!=end;i++) {
        h = modm(h * 1315423911ULL + static_cast<uint64_t>(*i));
    }
    return h;
}

inline bool verify_window(const uint32_t* a, const uint32_t* b, int w) {
    return memcmp(a, b, w * sizeof(uint32_t)) == 0;
}

// CRC32 of the file's contents, 0 if it cannot be read
unsigned long calculate_file_crc32(const std::string& filename);

/* @brief Generate a compile time string constant hash, for switching over
 * strings
 * Source: https://stackoverflow.com/questions/16388510
 */
constexpr unsigned int str_cth(const char* str, int h = 0) {
	return !str[h] ? 5381 : (str_cth(str, h + 1) * 33) ^ str[h];
}

#define STRCASE(x) case str_cth(x) 