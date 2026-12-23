#include "binary/direct.hpp"
#include "model/database.hpp"
#include "model/view.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <zlib.h>

namespace {

uint32_t crc_of_range(uint32_t crc, const uint8_t* data, size_t size) {
    while (size) {
        const uInt part = (uInt)std::min<size_t>(size, 1u << 30);
        crc = (uint32_t)crc32(crc, data, part);
        data += part;
        size -= part;
    }
    return crc;
}

template <typename T>
bool read_at(const MappedFile& file, size_t offset, T& out) {
    if (offset > file.size() || file.size() - offset < sizeof(T)) return false;
    memcpy(&out, file.data() + offset, sizeof(T));
    return true;
}

// The CRC of the mapped parts of a PE file, nothing if it is not one
std::optional<uint32_t> pe_image_crc(const MappedFile& file) {
    uint16_t mz = 0;
    uint32_t pe_offset = 0, signature = 0;
    if (!read_at(file, 0, mz) || mz != 0x5A4D || !read_at(file, 0x3C, pe_offset)) return std::nullopt;
    if (!read_at(file, pe_offset, signature) || signature != 0x00004550) return std::nullopt;

    const size_t coff = (size_t)pe_offset + 4, opt = coff + 20;
    uint16_t section_count = 0, opt_size = 0, magic = 0;
    if (!read_at(file, coff + 2, section_count) || !read_at(file, coff + 16, opt_size) || !read_at(file, opt, magic))
        return std::nullopt;
    if (magic != 0x10B && magic != 0x20B) return std::nullopt;

    const size_t checksum_at = opt + 0x40;
    const size_t security_at = opt + (magic == 0x20B ? 0x70 : 0x60) + 4 * 8;   // DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY]
    uint32_t header_size = 0;
    if (!read_at(file, opt + 0x3C, header_size)) return std::nullopt;
    const size_t sections_at = opt + opt_size;
    const size_t headers = std::min<size_t>(std::max<size_t>(header_size, sections_at + (size_t)section_count * 40), file.size());
    if (security_at + 8 > headers || sections_at + (size_t)section_count * 40 > headers) return std::nullopt;

    std::vector<uint8_t> head(file.data(), file.data() + headers);
    memset(head.data() + checksum_at, 0, 4);
    memset(head.data() + security_at, 0, 8);
    uint32_t crc = crc_of_range((uint32_t)crc32(0L, Z_NULL, 0), head.data(), head.size());

    for (uint16_t i = 0; i < section_count; i++) {
        const uint8_t* s = head.data() + sections_at + (size_t)i * 40;
        uint32_t raw_size, raw_offset;
        memcpy(&raw_size, s + 16, 4);
        memcpy(&raw_offset, s + 20, 4);
        if (raw_offset >= file.size()) continue;
        crc = crc_of_range(crc, file.data() + raw_offset, std::min<size_t>(raw_size, file.size() - raw_offset));
    }
    return crc;
}

// An unsigned integer of the file in the given byte order, false if it is not all in the file
bool read_uint(const MappedFile& file, size_t offset, size_t width, bool big_endian, uint64_t& out) {
    if (offset > file.size() || file.size() - offset < width) return false;
    out = 0;
    for (size_t i = 0; i < width; i++) {
        const uint8_t byte = file.data()[offset + (big_endian ? i : width - 1 - i)];
        out = (out << 8) | byte;
    }
    return true;
}

// The CRC of ranges of the file, with the bytes in zeroed (sorted by offset, may overlap) read as 0
uint32_t crc_with_zeros(uint32_t crc, const MappedFile& file, size_t offset, size_t size,
        const std::vector<std::pair<size_t, size_t>>& zeroed) {
    static const uint8_t zeros[4096] = {};
    const size_t end = offset + size;
    for (const auto& [z_begin, z_end] : zeroed) {
        if (z_end <= offset || z_begin >= end) continue;
        if (z_begin > offset) {
            crc = crc_of_range(crc, file.data() + offset, z_begin - offset);
            offset = z_begin;
        }
        for (const size_t stop = std::min(z_end, end); offset < stop;) {
            const size_t k = std::min(stop - offset, sizeof(zeros));
            crc = crc_of_range(crc, zeros, k);
            offset += k;
        }
    }
    return offset < end ? crc_of_range(crc, file.data() + offset, end - offset) : crc;
}

// The CRC of the mapped parts of an ELF file, nothing if it is not one. Those are the PT_LOAD segments, in the
// order of the program headers, and the program headers themselves. Left out, as zeros, are what strip, objcopy
// or adding a section that is not loaded (symbols, debug info, a signature) change although no code changes:
// the ELF header's fields about the section headers, which are not loaded, and the SFrame stack trace data
// (PT_GNU_SFRAME), which only unwinders read and which objcopy encodes again
std::optional<uint32_t> elf_image_crc(const MappedFile& file) {
    if (file.size() < 16 || memcmp(file.data(), "\x7f" "ELF", 4) != 0) return std::nullopt;
    const uint8_t elf_class = file.data()[4], data = file.data()[5];
    if ((elf_class != 1 && elf_class != 2) || (data != 1 && data != 2)) return std::nullopt;
    const bool is64 = elf_class == 2, be = data == 2;
    const size_t word = is64 ? 8 : 4;

    // ELF header fields: e_phoff, e_shoff, e_phentsize, e_phnum, then e_shentsize, e_shnum and e_shstrndx
    const size_t header_size = is64 ? 64 : 52;
    const size_t phoff_at = is64 ? 0x20 : 0x1C, shoff_at = is64 ? 0x28 : 0x20;
    const size_t phentsize_at = is64 ? 0x36 : 0x2A, phnum_at = phentsize_at + 2, shentsize_at = phnum_at + 2;

    uint64_t phoff, phentsize, phnum;
    if (file.size() < header_size || !read_uint(file, phoff_at, word, be, phoff)
            || !read_uint(file, phentsize_at, 2, be, phentsize) || !read_uint(file, phnum_at, 2, be, phnum))
        return std::nullopt;
    const size_t entry_size = is64 ? 56 : 32;
    if (phnum == 0xFFFF || phentsize < entry_size) return std::nullopt;     // PN_XNUM: the count is in a section header
    if (phoff > file.size() || (file.size() - phoff) / phentsize < phnum) return std::nullopt;

    // Program header fields: p_type, p_offset, p_filesz, p_memsz
    const size_t p_offset_at = is64 ? 0x08 : 0x04, p_filesz_at = is64 ? 0x20 : 0x10, p_memsz_at = is64 ? 0x28 : 0x14;
    constexpr uint64_t PT_LOAD = 1, PT_GNU_SFRAME = 0x6474e554;

    std::vector<std::pair<size_t, size_t>> zeroed {
        { shoff_at, shoff_at + word },
        { shentsize_at, shentsize_at + 6 },
    };
    std::vector<std::pair<size_t, size_t>> segments;
    for (uint64_t i = 0; i < phnum; i++) {
        const size_t ph = (size_t)(phoff + i * phentsize);
        uint64_t type, offset, filesz;
        if (!read_uint(file, ph, 4, be, type) || !read_uint(file, ph + p_offset_at, word, be, offset)
                || !read_uint(file, ph + p_filesz_at, word, be, filesz))
            return std::nullopt;
        if (offset >= file.size()) continue;
        const size_t end = (size_t)offset + (size_t)std::min<uint64_t>(filesz, file.size() - offset);
        if (type == PT_LOAD) {
            segments.push_back({ (size_t)offset, end });
        } else if (type == PT_GNU_SFRAME) {
            zeroed.push_back({ (size_t)offset, end });
            zeroed.push_back({ ph + p_filesz_at, ph + p_filesz_at + word });
            zeroed.push_back({ ph + p_memsz_at, ph + p_memsz_at + word });
        }
    }
    std::sort(zeroed.begin(), zeroed.end());

    uint32_t crc = crc_with_zeros((uint32_t)crc32(0L, Z_NULL, 0), file, 0, header_size, zeroed);
    crc = crc_with_zeros(crc, file, (size_t)phoff, (size_t)(phnum * phentsize), zeroed);
    for (const auto& [begin, end] : segments) crc = crc_with_zeros(crc, file, begin, end - begin, zeroed);
    return crc;
}

} // namespace

uint32_t image_crc(const MappedFile& file) {
    if (const std::optional<uint32_t> crc = pe_image_crc(file)) return *crc;
    if (const std::optional<uint32_t> crc = elf_image_crc(file)) return *crc;
    return crc_of_range((uint32_t)crc32(0L, Z_NULL, 0), file.data(), file.size());
}

MappedFile::MappedFile(std::vector<uint8_t> bytes)
    : owned_(std::move(bytes)) {
    data_ = owned_.data();
    size_ = owned_.size();
}

#ifndef _WIN32

#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

struct MappedFile::Impl {
    int fd;
};

MappedFile::MappedFile(const std::string& path)
    : path_(path), impl_(new Impl()) {
    impl_->fd = open(path.c_str(), O_RDONLY);
    if (impl_->fd == -1) throw std::runtime_error("Invalid path: \"" + path + "\"");
    size_ = lseek(impl_->fd, 0, SEEK_END);
    data_ = (uint8_t*)mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, impl_->fd, 0);
    if (data_ == MAP_FAILED) {
        data_ = nullptr;
        throw std::runtime_error("mmap failed for path: \"" + path + "\"");
    }
}

MappedFile::~MappedFile() {
    if (impl_) {
        if (data_) munmap(data_, size_);        // owned bytes have no impl_
        if (impl_->fd != -1) close(impl_->fd);
        delete impl_;
    } 

}

#else

#include <windows.h>

struct MappedFile::Impl {
    HANDLE file;
    HANDLE mapping;
};

MappedFile::MappedFile(const std::string& path) : path_(path) {
    impl_ = new Impl{};
    impl_->file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    size_ = GetFileSize((HANDLE)impl_->file, NULL);

    impl_->mapping = CreateFileMapping((HANDLE)impl_->file, NULL, PAGE_READONLY, 0, 0, NULL);
    data_ = (uint8_t*)MapViewOfFile((HANDLE)impl_->mapping, FILE_MAP_READ, 0, 0, 0);
}

MappedFile::~MappedFile() {
    if (!impl_) return;
    if (data_) UnmapViewOfFile(data_);
    if (impl_->mapping != NULL) CloseHandle((HANDLE)impl_->mapping);
    if (impl_->file != INVALID_HANDLE_VALUE) CloseHandle((HANDLE)impl_->file);
}

#endif

void register_module(BCCodeProviderRegistry& registry, const BCModule& module, std::shared_ptr<MappedFile> file) {
    try {
        std::unique_ptr<DirectCodeProvider> provider = std::make_unique<DirectCodeProvider>(file, module.start, module.end);

        const uint8_t* h = file->data();
        if (file->size() >= 4 && h[0] == 'M' && h[1] == 'Z')                      provider->parse_pe();
        else if (file->size() >= 4 && memcmp(h, "\x7f" "ELF", 4) == 0)  provider->parse_elf();

        provider->init_cs_handler();

        registry.register_provider(module, std::move(provider));
        printf("Successfully registered module %s\n", module.name.c_str());

    } catch (const std::runtime_error& e) {
        printf("Failed to register module %s\n", e.what());
    }
}

BCCodeProviderRegistry resolve_modules(const std::string& path, BCDatabase& db, BCStatusViewModel& sv,
        BCModuleFiles* files) {
    BCCodeProviderRegistry registry;

    sv.setup_job("Resolving modules", db.store.modules().size());
    int mr_progress = 0;

    std::filesystem::path p(path);
    std::string dirname = std::filesystem::path(p.filename().string() + ".modules").string();
    std::filesystem::path mod_dir = p.parent_path() / dirname;
    printf("Module path: %s\n", mod_dir.u8string().c_str());

    for (const auto& mod : db.store.modules()) {
        sv.update_job_progress(mr_progress++);    // modules that fail count too

        char prefix[5];
        snprintf(prefix, sizeof(prefix), "%04d", mod->file_index);
        std::string buf = std::string(prefix) + "_" + mod->file_name;
        std::string target_path = std::filesystem::path(mod_dir / std::string(buf)).u8string();

        printf("Target: %s\n", target_path.c_str());

        if (!std::filesystem::exists(target_path)) {
            printf("Warning: Module %s not found in the modules directory, falling back to loading from OS path %s\n",
                mod->name.c_str(), mod->path.c_str()
            );
            target_path = mod->path;
            if (!std::filesystem::exists(target_path)) {
                printf("Failed to register module %s (not found)\n", mod->name.c_str());
                continue;
            }
        }

        try {
            std::shared_ptr<MappedFile> file = std::make_shared<MappedFile>(target_path);
            if (files) (*files)[mod->file_index] = file;
            register_module(registry, *mod, std::move(file));

        } catch (const std::runtime_error& e) {
            printf("Failed to register module %s\n", e.what());
        }
    }
    sv.update_job_progress(mr_progress);
    return registry;
}