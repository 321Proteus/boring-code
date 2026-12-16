#pragma once

#include "model/address.hpp"
#include "model/object.hpp"
#include <cstdint>
#include <memory>
#include <vector>

class BCDatabase;
class BCStatusViewModel;

struct BCInstruction {
    uint64_t va;
    uint16_t size;
    std::string mnemonic;
    std::string op_str;
    std::vector<uint8_t> bytes;
};
class BCCodeProvider {
public:
    
    BCAddr start, end;

    BCCodeProvider(BCAddr start, BCAddr end)
        : start(start), end(end) {}

    virtual std::vector<uint8_t> get_instructions(BCAddr runtime_base, BCAddr va, size_t count) = 0;
    virtual std::vector<BCInstruction> get_bb(BCAddr va) = 0;
    virtual bool is_64bit() const = 0;

    // Finds the closest exported symbol at or before va. offset is the distance from its start
    // (0 means va is exactly the function entry). Returns false if the provider has no symbols.
    virtual bool resolve_symbol(BCAddr va, std::string& name, uint64_t& offset) const {
        return false;
    }
    // Name of the file's section (".text", "UPX0") that va lies in
    virtual std::string section_name(BCAddr va) const {
        return {};
    }
    virtual ~BCCodeProvider() = default;

};

class BCCodeProviderRegistry {
public:

    BCCodeProvider* find(BCAddr addr) const;
    void register_provider(BCModule mod, std::unique_ptr<BCCodeProvider> prov);

private:
    struct Entry {
        BCAddr start;
        BCAddr end;
        // BCObjectId module_id;
        std::unique_ptr<BCCodeProvider> provider;
    };

    std::vector<Entry> mapping;
    mutable int last_index = -1;
};

// Labels every object that is entered from a different module with the export it lands on
// (call/jmp through a computed address into e.g. ntdll).
void resolve_cross_module_symbols(BCDatabase& db, const BCCodeProviderRegistry& registry, BCStatusViewModel& sv);
