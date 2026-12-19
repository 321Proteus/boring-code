#include "binary/direct.hpp"
#include "model/database.hpp"
#include "model/view.hpp"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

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