#pragma once

#include <capstone/capstone.h>
#include "model/address.hpp"
#include "model/view.hpp"
#include "binary/provider.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

class MappedFile {
public:
    MappedFile(const std::string& path);
    MappedFile(std::vector<uint8_t> bytes);     // holds a copy that is not on disk
    ~MappedFile();

    const uint8_t* data() const { return data_; };
    size_t size() const { return size_; };
    // Where it was read from, empty if it was not read from a file
    const std::string& path() const { return path_; }

private:
    std::string path_;
    uint8_t* data_ = nullptr;
    size_t size_ = 0;

    struct Impl;
    Impl* impl_ = nullptr;
    std::vector<uint8_t> owned_;
};

// CRC32 of what a loader maps from the file, so that two files differing only in parts that are not loaded have
// the same image. For a PE: the headers, without the checksum and the certificate table entry, and the raw data of
// every section (not: the signature, the checksum, data appended after the sections). For an ELF: the program
// headers and the PT_LOAD segments, with the ELF header's section header fields and the SFrame stack trace data
// left out (not: section headers, symbols, debug info, appended data). Any other file is all image
uint32_t image_crc(const MappedFile& file);

struct BCFileSection {
    uint64_t va;
    uint32_t offset;
    uint32_t raw_size;
    uint32_t virtual_size;
};

struct BCNamedSection {
    uint64_t rva;
    uint64_t size;      // in memory
    std::string name;
};

struct BCSymbol {
    uint64_t rva;
    std::string name;
};

class DirectCodeProvider : public BCCodeProvider {
private:

    std::vector<BCSymbol> symbols;
    std::vector<BCFileSection> sections;
    // Kept apart from sections: it also has the ones with no bytes in the file
    std::vector<BCNamedSection> names;
    std::shared_ptr<MappedFile> file;
    csh handle = 0;
    BCAddr image_base;
    bool is_x64;

    bool is_bb_end(cs_insn* instr) const {
        if (!instr || !instr->detail) return false;
        for (int i=0;i<instr->detail->groups_count;i++) {
            uint8_t group = instr->detail->groups[i];
            if (
                group == CS_GRP_BRANCH_RELATIVE ||
                group == CS_GRP_CALL || 
                group == CS_GRP_IRET ||
                group == CS_GRP_JUMP ||
                group == CS_GRP_RET ||
                group == CS_GRP_INT
            ) return true;
        }
        return false;
    }

    bool has_imm_target(cs_insn* insn) const {

        if (!insn || !insn->detail) return false;

        for (int i=0;i<insn->detail->groups_count;i++) {
            uint8_t g = insn->detail->groups[i];
            if (g == CS_GRP_JUMP || g == CS_GRP_CALL || g == CS_GRP_BRANCH_RELATIVE) {
                const auto& ops = insn->detail->x86;
                if (ops.op_count > 0 && ops.operands[0].type == X86_OP_IMM) return true;
            }
        }
        return false;

    }

    template<typename T>
    static T read(const uint8_t* p, bool big_endian) {
        T a = 0;
        if (big_endian) for (int i=0;i<sizeof(T);i++) a = (a << 8) | p[i];
        else memcpy(&a, p, sizeof(T));
        return a;
    }

    const uint8_t* at_rva(uint64_t rva, size_t len) const {
        ptrdiff_t off = rva_to_file_offset(rva);
        if (off < 0 || (size_t)off + len > file->size()) return nullptr;

        return file->data() + off;
    }

    bool read_cstr(const uint8_t* p, std::string& out) const {
        const uint8_t* end = file->data() + file->size();
        const uint8_t* q = p;
        while (q < end && *q) q++;
        if (q >= end || q - p > 512) return false;

        out.assign((const char*)p, q - p);
        return true;
    }

    void finish_symbols() {
        std::sort(symbols.begin(), symbols.end(), [](const BCSymbol& a, const BCSymbol& b) {
            return a.rva != b.rva ? a.rva < b.rva : a.name < b.name;
        });

        std::vector<BCSymbol> merged;
        for (BCSymbol& s : symbols) {
            if (!merged.empty() && merged.back().rva == s.rva) {
                if (("/" + merged.back().name + "/").find("/" + s.name + "/") == std::string::npos)
                    merged.back().name += "/" + s.name;

            } else merged.push_back(std::move(s));
        }

        symbols = std::move(merged);
        printf("Loaded %zu exported symbols\n", symbols.size());
    }

    void parse_pe_exports(const uint8_t* opt) {

        const uint8_t* dd = opt + (is_x64 ? 0x70 : 0x60);  // DataDirectory[0] = exports
        uint32_t dir_rva, dir_size;
        memcpy(&dir_rva, dd, 4); memcpy(&dir_size, dd + 4, 4);
        if (!dir_rva) return;

        const uint8_t* ed = at_rva(dir_rva, 40);
        if (!ed) return;

        uint32_t ord_base, n_funcs, n_names, funcs_rva, names_rva, ords_rva;
        memcpy(&ord_base,  ed + 0x10, 4);
        memcpy(&n_funcs,   ed + 0x14, 4);
        memcpy(&n_names,   ed + 0x18, 4);
        memcpy(&funcs_rva, ed + 0x1C, 4);
        memcpy(&names_rva, ed + 0x20, 4);
        memcpy(&ords_rva,  ed + 0x24, 4);

        if (n_funcs > 0x100000 || n_names > 0x100000) return;

        const uint8_t* funcs = at_rva(funcs_rva, (size_t)n_funcs * 4);
        const uint8_t* names = at_rva(names_rva, (size_t)n_names * 4);
        const uint8_t* ords  = at_rva(ords_rva,  (size_t)n_names * 2);
        if (!funcs) return;

        std::vector<std::string> by_index(n_funcs);
        if (names && ords) {
            for (uint32_t i=0;i<n_names;i++) {
                uint32_t name_rva; uint16_t idx;
                memcpy(&name_rva, names + i*4, 4);
                memcpy(&idx, ords + i*2, 2);
                const uint8_t* str = at_rva(name_rva, 1);
                if (idx < n_funcs && str) read_cstr(str, by_index[idx]);
            }
        }

        for (uint32_t i=0;i<n_funcs;i++) {
            uint32_t frva; memcpy(&frva, funcs + i*4, 4);
            if (!frva) continue;
            // Forwarded export: the RVA points at a "dll.Func" string inside the export dir, not code
            if (frva >= dir_rva && frva < dir_rva + dir_size) continue;
            symbols.push_back({ frva, by_index[i].empty()
                ? "#" + std::to_string(ord_base + i) : by_index[i] });
        }

        finish_symbols();
    }

    void parse_elf_symbols(bool is_be) {

        const uint8_t* base = file->data();
        size_t fsize = file->size();

        uint64_t shoff = is_x64 ? read<uint64_t>(base + 0x28, is_be) : read<uint32_t>(base + 0x20, is_be);
        uint16_t shentsize = read<uint16_t>(base + (is_x64 ? 0x3A : 0x2E), is_be);
        uint16_t shnum     = read<uint16_t>(base + (is_x64 ? 0x3C : 0x30), is_be);
        if (!shoff || !shentsize || shoff + (uint64_t)shnum * shentsize > fsize) return;

        auto shdr = [&](uint32_t i) { return base + shoff + (uint64_t)i * shentsize; };

        for (uint16_t i=0;i<shnum;i++) {
            const uint8_t* sh = shdr(i);
            uint32_t type = read<uint32_t>(sh + 4, is_be);
            if (type != 2 && type != 11) continue;  // SHT_SYMTAB, SHT_DYNSYM

            uint64_t off, size, entsize; uint32_t link;
            if (is_x64) {
                off = read<uint64_t>(sh + 0x18, is_be); size = read<uint64_t>(sh + 0x20, is_be);
                link = read<uint32_t>(sh + 0x28, is_be); entsize = read<uint64_t>(sh + 0x38, is_be);
            } else {
                off = read<uint32_t>(sh + 0x10, is_be); size = read<uint32_t>(sh + 0x14, is_be);
                link = read<uint32_t>(sh + 0x18, is_be); entsize = read<uint32_t>(sh + 0x24, is_be);
            }
            if (!entsize || link >= shnum || off + size > fsize) continue;

            const uint8_t* strsh = shdr(link);
            uint64_t stroff = is_x64 ? read<uint64_t>(strsh + 0x18, is_be) : read<uint32_t>(strsh + 0x10, is_be);
            uint64_t strsize = is_x64 ? read<uint64_t>(strsh + 0x20, is_be) : read<uint32_t>(strsh + 0x14, is_be);
            if (stroff + strsize > fsize) continue;

            for (uint64_t e = 0; e + entsize <= size; e += entsize) {
                const uint8_t* sym = base + off + e;
                uint32_t st_name = read<uint32_t>(sym, is_be);
                uint8_t info; uint16_t shndx; uint64_t value;

                if (is_x64) {
                    info = sym[4]; shndx = read<uint16_t>(sym + 6, is_be); value = read<uint64_t>(sym + 8, is_be);
                } else {
                    value = read<uint32_t>(sym + 4, is_be); info = sym[12]; shndx = read<uint16_t>(sym + 14, is_be);
                }

                uint8_t stype = info & 0xF;
                if (shndx == 0 || (stype != 2 && stype != 10) || !value || st_name >= strsize) continue;
                std::string name;
                if (read_cstr(base + stroff + st_name, name)) symbols.push_back({ value, name });
            }
        }

        finish_symbols();
    }

    void parse_elf_section_names(bool is_be) {

        const uint8_t* base = file->data();
        size_t fsize = file->size();
        if (fsize < (is_x64 ? 0x40u : 0x34u)) return;

        uint64_t shoff = is_x64 ? read<uint64_t>(base + 0x28, is_be) : read<uint32_t>(base + 0x20, is_be);
        uint16_t shentsize = read<uint16_t>(base + (is_x64 ? 0x3A : 0x2E), is_be);
        uint16_t shnum     = read<uint16_t>(base + (is_x64 ? 0x3C : 0x30), is_be);
        uint16_t shstrndx  = read<uint16_t>(base + (is_x64 ? 0x3E : 0x32), is_be);
        if (!shoff || shentsize < (is_x64 ? 0x40 : 0x28) || shstrndx >= shnum
            || shoff > fsize || (uint64_t)shnum * shentsize > fsize - shoff) return;

        auto shdr = [&](uint32_t i) { return base + shoff + (uint64_t)i * shentsize; };

        const uint8_t* strsh = shdr(shstrndx);
        uint64_t stroff = is_x64 ? read<uint64_t>(strsh + 0x18, is_be) : read<uint32_t>(strsh + 0x10, is_be);
        uint64_t strsize = is_x64 ? read<uint64_t>(strsh + 0x20, is_be) : read<uint32_t>(strsh + 0x14, is_be);
        if (stroff > fsize || strsize > fsize - stroff) return;

        for (uint16_t i=0;i<shnum;i++) {
            const uint8_t* sh = shdr(i);
            uint32_t name_off = read<uint32_t>(sh, is_be);
            uint32_t type = read<uint32_t>(sh + 4, is_be);
            uint64_t flags = is_x64 ? read<uint64_t>(sh + 8, is_be) : read<uint32_t>(sh + 8, is_be);
            uint64_t addr = is_x64 ? read<uint64_t>(sh + 0x10, is_be) : read<uint32_t>(sh + 0x0C, is_be);
            uint64_t size = is_x64 ? read<uint64_t>(sh + 0x20, is_be) : read<uint32_t>(sh + 0x14, is_be);

            if (!(flags & 0x2) || ((flags & 0x400) && type == 8) || name_off >= strsize) continue;

            std::string name;
            if (read_cstr(base + stroff + name_off, name)) names.push_back({ addr, size, name });
        }
    }

    void sort_finish_parse() {

        if (sections.empty()) {
            throw std::runtime_error("Warning: Parsing succeeded, but no code sections were found. This usually indicates a corrupted binary");
            return;
        }

        std::sort(sections.begin(), sections.end(),
            [](const BCFileSection& a, const BCFileSection& b) {
                return a.va < b.va;
            });

        printf("Parsed %zu sections ranging from %llX to %llX\n", sections.size(), sections[0].va, sections.back().va + sections.back().virtual_size);
    }

public:

    DirectCodeProvider(std::shared_ptr<MappedFile> file, BCAddr start, BCAddr end)
        : BCCodeProvider(start, end), file(std::move(file)) {}

    void parse_pe() {

        if (file->size() < 0x100) throw std::runtime_error("File too small");

        uint32_t pe_offset;
        memcpy(&pe_offset, file->data() + 60, sizeof(pe_offset));

        if (pe_offset + 4 > file->size()) throw std::runtime_error("Bad PE offset");
        if (memcmp(file->data() + pe_offset, "PE\0\0", 4) != 0) throw std::runtime_error("Not a PE file");

        const uint8_t* coff = file->data() + pe_offset + 4;

        uint16_t section_count, size_of_opt_header;

        memcpy(&size_of_opt_header, coff + 16, 2);
        memcpy(&section_count, coff + 2, 2);

        const uint8_t* opt = coff + 20;
        uint16_t pe_magic; memcpy(&pe_magic, opt, 2);
        
        if (pe_magic == 0x10B) {
            is_x64 = false;
            uint32_t base32;
            memcpy(&base32, opt + 0x1C, 4);
            image_base = base32; 
        } else if (pe_magic == 0x20B) {
            is_x64 = true;
            memcpy(&image_base, opt + 0x18, 8); 
        } else {
            throw std::runtime_error("Incorrect PE optional header magic");
        }

        const uint8_t* section_table = opt + size_of_opt_header;

        for (uint16_t i=0;i<section_count;i++) {

            const uint8_t* s = section_table + i * 40;
            BCFileSection section {};

            memcpy(&section.virtual_size,   s + 8,  4);  // Misc.VirtualSize
            memcpy(&section.va,             s + 12, 4);  // VirtualAddress
            memcpy(&section.raw_size,       s + 16, 4);  // SizeOfRawData
            memcpy(&section.offset,         s + 20, 4);  // PointerToRawData

            if (section.raw_size != 0) sections.push_back(section);

            // Not zero-terminated when all 8 bytes are used
            const char* name = reinterpret_cast<const char*>(s);
            names.push_back({ section.va, section.virtual_size ? section.virtual_size : section.raw_size,
                std::string(name, strnlen(name, 8)) });
        
        }

        sort_finish_parse();
        parse_pe_exports(opt);

    }

    void parse_elf() {

        if (file->size() < 16) throw std::runtime_error("File too small");
        
        is_x64      = file->data()[4] == 0x2;
        bool is_be  = file->data()[5] == 0x2;

        const size_t phoff_off      = is_x64 ? 32 : 28;
        const size_t phentsize_off  = is_x64 ? 54 : 42;
        const size_t phnum_off      = is_x64 ? 56 : 44;

        if (file->size() < phnum_off + 2) throw std::runtime_error("ELF header truncated");

        BCAddr ph_offset = is_x64 ? read<uint64_t>(file->data() + phoff_off, is_be)
                                    : read<uint32_t>(file->data() + phoff_off, is_be);

        uint16_t ph_count  = read<uint16_t>(file->data() + phnum_off, is_be);
        uint16_t ph_entry  = read<uint16_t>(file->data() + phentsize_off, is_be);
        
        for (int i=0;i<ph_count;i++) {
            const uint8_t* ph = file->data() + ph_offset + i * ph_entry;
            if (ph + ph_entry > file->data() + file->size()) {
                throw std::runtime_error("Entry header is malformed");
            }
            uint32_t p_type = read<uint32_t>(ph, is_be);
            if (p_type != 1) continue; // PT_LOAD == 1

            BCFileSection entry {};
            if (is_x64) {
                entry.offset        = read<uint64_t>(ph + 8,  is_be); // p_offset
                entry.va            = read<uint64_t>(ph + 16, is_be); // p_vaddr
                entry.raw_size      = read<uint64_t>(ph + 32, is_be); // p_filesz
                entry.virtual_size  = read<uint64_t>(ph + 40, is_be); // p_memsz
            } else {
                entry.offset        = read<uint32_t>(ph + 4,  is_be); // p_offset
                entry.va            = read<uint32_t>(ph + 8,  is_be); // p_vaddr
                entry.raw_size      = read<uint32_t>(ph + 16, is_be); // p_filesz
                entry.virtual_size  = read<uint32_t>(ph + 20, is_be); // p_memsz
            }
            sections.push_back(entry);
        }

        sort_finish_parse();
        parse_elf_symbols(is_be);
        parse_elf_section_names(is_be);

    }

    ptrdiff_t rva_to_file_offset(uint64_t rva) const {

        int target_section = -1;

        int l = 0; int r = sections.size() - 1;

        while (l <= r) {
            int m = (l+r) / 2;
            const BCFileSection& sec = sections[m];

            if (rva < sec.va) {
                r = m-1;
            } else if (rva >= sec.va + sec.raw_size) {
                l = m+1;
            } else {
                uint64_t delta = rva - sec.va;
                if (delta >= sec.raw_size) return -1;
                target_section = m;
                break;
            }
        }
        
        if (target_section != -1) {
            const BCFileSection& sec = sections[target_section];
            uint64_t delta = rva - sec.va;
            if (delta >= sec.raw_size) return -1;
            return sec.offset + delta;
        }

        return -1;

    }

    void init_cs_handler() {
        cs_err err = cs_open(CS_ARCH_X86, is_x64 ? CS_MODE_64 : CS_MODE_32, &handle);
        if (err != CS_ERR_OK)
            throw std::runtime_error(std::string("Capstone init failed: ") + cs_strerror(err));
        cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON);
    }

    std::vector<uint8_t> get_instructions(BCAddr runtime_base, BCAddr va, size_t count) override {

        if (va < runtime_base) return {};
        size_t rva = va - runtime_base;
        ptrdiff_t offset = rva_to_file_offset(rva);

        if (offset < 0 || static_cast<size_t>(offset) + count > file->size()) return {};
        
        const uint8_t* start = file->data() + offset;
        return std::vector<uint8_t>(start, start + count);

    }

    bool is_64bit() const override { return is_x64; }

    std::vector<BCInstruction> get_bb(BCAddr va) override {

        std::vector<BCInstruction> v;

        if (va < start) return v;

        ptrdiff_t rva = va - start;
        ptrdiff_t offset = rva_to_file_offset(rva);

        // printf("VA 0x%lX, RVA 0x%lX, offset 0x%lX\n", va, rva, offset);
        if (offset < 0 || static_cast<size_t>(offset) > file->size()) return v;

        const uint8_t* ptr = file->data() + offset;
        size_t size = file->size() - offset;

        cs_insn* insn;  

        while (true) {

            size_t count = cs_disasm(handle, ptr, size, va, 1, &insn);
            if (count == 0) break;

            BCInstruction inst = {
                va, insn->size, insn->mnemonic, insn->op_str, { insn->bytes, insn->bytes + insn->size }
            };


            ptr += insn->size;
            size -= insn->size;
            va += insn->size;

            bool end  = is_bb_end(insn);

            if (end && has_imm_target(insn)) {
                uint64_t target = insn->detail->x86.operands[0].imm;
                if (!is_x64) target = (uint32_t)target;
                inst.op_str = to_hex(target);
            }

            v.push_back(std::move(inst));
            cs_free(insn, count);
            if (end) break;

        }

        return v;

    }

    std::string section_name(BCAddr va) const override {
        if (va < start) return {};
        uint64_t rva = va - start;

        for (const BCNamedSection& sec : names)
            if (rva >= sec.rva && rva - sec.rva < sec.size) return sec.name;

        return {};
    }

    bool resolve_symbol(BCAddr va, std::string& name, uint64_t& offset) const override {
        if (symbols.empty() || va < start) return false;
        uint64_t rva = va - start;
        auto it = std::upper_bound(symbols.begin(), symbols.end(), rva,
            [](uint64_t r, const BCSymbol& s) { return r < s.rva; });
        if (it == symbols.begin()) return false;
        --it;
        name = it->name;
        offset = rva - it->rva;
        
        return true;
    }

    ~DirectCodeProvider() {
        cs_close(&handle);
    }

};

// The files modules are read from, by BCModule::file_index
using BCModuleFiles = std::map<uint32_t, std::shared_ptr<MappedFile>>;

// Parses a module's file and adds a provider for it. Failures are printed
void register_module(BCCodeProviderRegistry& registry, const BCModule& module, std::shared_ptr<MappedFile> file);

// Finds the modules next to the trace or where they were loaded from. files receives what was used
BCCodeProviderRegistry resolve_modules(const std::string& path, BCDatabase& db, BCStatusViewModel& sv,
    BCModuleFiles* files = nullptr);