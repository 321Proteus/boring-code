#include "binary/provider.hpp"
#include "model/address.hpp"
#include "model/object.hpp"
#include "model/database.hpp"
#include "format/format.h"
#include <algorithm>
#include <iterator>

BCCodeProvider* BCCodeProviderRegistry::find(BCAddr addr) const {
    if (last_index >= 0 && addr >= mapping[last_index].start && addr < mapping[last_index].end)
        return mapping[last_index].provider.get();

    auto it = std::upper_bound(
        mapping.begin(), mapping.end(), addr,
        [](BCAddr addr, const Entry& e) {
            return addr < e.start;
    });

    if (it == mapping.begin()) return nullptr;
    it--;
    if (addr >= it->start && addr < it->end) {
        last_index = std::distance(mapping.begin(), it);
        return it->provider.get();
    }
    return nullptr;
}

void BCCodeProviderRegistry::register_provider(BCModule mod, std::unique_ptr<BCCodeProvider> prov) {
    auto pos = std::lower_bound(
        mapping.begin(), mapping.end(), mod.start,
        [](const Entry& e, BCAddr addr) {
            return e.start < addr;
    });
    Entry e { mod.start, mod.end, std::move(prov) };
    mapping.insert(pos, std::move(e));
}


void resolve_cross_module_symbols(BCDatabase& db, const BCCodeProviderRegistry& registry, BCStatusViewModel& sv) {

    auto resolve = [&](BCObject& obj) {
        obj.symbol.clear();
        if (obj.prevs.empty()) return;

        BCAddr entry = obj.primary_addr();
        BCModule* mod = db.store.get_module_by_addr(entry);
        if (!mod) return;

        bool crosses = false;
        for (const Neighbor& prev : obj.prevs) {
            BCObject* p = db.store.get(prev.id);
            if (!p) continue;

            auto addrs = p->get_code_addrs();
            if (addrs.empty()) continue;

            BCModule* pm = db.store.get_module_by_addr(addrs.back());
            if (pm && pm != mod) { crosses = true; break; }
        }

        if (!crosses) return;

        BCCodeProvider* prov = registry.find(entry);
        if (!prov) return;

        std::string name; uint64_t off = 0;
        if (!prov->resolve_symbol(entry, name, off)) return;

        obj.symbol = mod->name + "!" + name;
        if (off != 0) {
            obj.symbol += "+" + to_hex(off) + " (approx.)";
            return;
        }

        std::string unique = obj.symbol;
        for (int n = 2; ; n++) {
            BCObject* other = db.store.get_by_name(unique);
            if (!other || other == &obj) break;

            unique = obj.symbol + " (" + std::to_string(n) + ")";
        }

        if (unique != obj.name) db.store.rename(obj.id, unique);
    };

    sv.setup_job("Resolving cross-module symbols",
        db.store.basic_blocks().size() + db.store.blocks().size() + db.store.loops().size());
    uint64_t progress = 0;

    for (auto& o : db.store.basic_blocks()) { resolve(*o); sv.update_job_progress(++progress); }
    for (auto& o : db.store.blocks())       { resolve(*o); sv.update_job_progress(++progress); }
    for (auto& o : db.store.loops())        { resolve(*o); sv.update_job_progress(++progress); }

    auto refresh = [&](BCObject& o) {
        for (Neighbor& n : o.prevs) if (BCObject* t = db.store.get(n.id)) n.name = t->name;
        for (Neighbor& n : o.nexts) if (BCObject* t = db.store.get(n.id)) n.name = t->name;
    };
    
    for (auto& o : db.store.basic_blocks()) refresh(*o);
    for (auto& o : db.store.blocks())       refresh(*o);
    for (auto& o : db.store.loops())        refresh(*o);
}
