#include <algorithm>
#include "view.hpp"
#include "model/object.hpp"
#include "model/view.hpp"
#include <iostream>

void display_object_info(const BCObject& object) {

    std::cout << '\n';
    std::cout << "Name: \t\t" << object.name << '\n';
    std::cout << "ID: \t\t" << object.id.index() << '\n';
    std::cout << "Usage count: \t" << object.usage_count.value << '\n';
    if (!object.symbol.empty()) std::cout << "Symbol: \t" << object.symbol << '\n';
    std::cout << '\n';

    if (object.prevs.size() == 0) {
        std::cout << "Predecessors: None\n";
    } else {
        std::cout << object.prevs.size() << " predecessors: \n";
        for (const Neighbor& prev : object.prevs)
            std::cout << "   " << prev.name << " (x" << prev.count << ")\n";
        std::cout << '\n';
    } 

    if (object.nexts.size() == 0) {
        std::cout << "Successors: None\n";
    } else {
        std::cout << object.nexts.size() << " successors: \n";
        for (const Neighbor& next : object.nexts)
            std::cout << "   " << next.name << " (x" << next.count << ")\n";
        std::cout << '\n';
    }
}

void ConsoleViewModel::show_details(const BCBlock& block) const {

    display_object_info(block);

    std::cout << "Locations (" << block.members.size() << "):\n";

    for (const BCObject* m : block.members) 
        std::cout << '\t' << m->name << '\n';

}

void ConsoleViewModel::show_details(const BCBasicBlock& bb) const {
    display_object_info(bb);
}

void ConsoleViewModel::show_details(const BCLoop& loop) const {
    display_object_info(loop);
    
    std::cout << "Members (" << loop.body.size() << "):\n";
    for (size_t i = 0; i < loop.body.size(); i++) {
        std::cout << '\t' << loop.body[i]->name;
        if (loop.body_iterations[i]) std::cout << " (x" << loop.body_iterations[i] << ")";
        std::cout << '\n';
    }
}

void ConsoleViewModel::show_details(const BCSyscall& syscall) const {
    display_object_info(syscall);
    
    std::cout << "Gateway: \t\t" << syscall.gateway << '\n';
    std::cout << "Syscall number: \t\t" << "0x" << to_hex(syscall.sysnum) << '\n';
    
    std::cout << "Arguments: \n";

    for (const BCSyscallArg arg : syscall.args) {

        std::cout << '\t';

        if (arg.ordinal == -1) std::cout << "Return value = ";
        else std::cout << '#' << static_cast<int>(arg.ordinal) << " = ";

        if (arg.value_pre == arg.value_post) std::cout << arg.value_post;
        else std::cout << arg.value_pre << " -> " << arg.value_post;

        std::cout << '\t';

    }

    if (syscall.mems.empty()) return;

    std::cout << "\nMemory: \n";

    for (const BCSyscallMem& mem : syscall.mems) {
        std::cout << "\t#" << static_cast<int>(mem.ordinal) << (mem.pre ? " in  " : " out ")
            << "0x" << to_hex(mem.addr) << " [" << mem.size << "] " << preview_syscall_mem(mem) << '\n';
    }

}

void ConsoleViewModel::show_details(const BCException& exception) const {
    display_object_info(exception);

    const bc_exception_trace_t& e = exception.info;

    std::cout << "Code: \t\t\t" << "0x" << to_hex(e.code) << '\n';
    std::cout << "Address: \t\t" << "0x" << to_hex(e.pc) << '\n';
    std::cout << "Thread: \t\t" << e.thread_id << '\n';

    std::cout << "Registers: \n";
    std::cout << "\tAX " << to_hex(e.xax) << "\tBX " << to_hex(e.xbx)
              << "\tCX " << to_hex(e.xcx) << "\tDX " << to_hex(e.xdx) << '\n';
    std::cout << "\tSI " << to_hex(e.xsi) << "\tDI " << to_hex(e.xdi)
              << "\tBP " << to_hex(e.xbp) << "\tSP " << to_hex(e.xsp) << '\n';
}

void ConsoleViewModel::show_trace(BCDatabase* db) const {
    
}

void ConsoleViewModel::setup_job(const std::string name, uint64_t size) {
    job = { name, size, 0 };
    std::cout << std::endl << name << "..." << std::endl;
}

void ConsoleViewModel::update_job_progress(uint64_t progress) {
    uint64_t size = job.size;
    if (progress % std::max<uint64_t>(size/1000, 1) == 0 || progress == size) {
        printf("\rProgress: %llu/%llu (%.1f%%)", progress, size, (float)progress/size*100);
    }

}

void ConsoleViewModel::show_error(const std::string& msg) {
    std::cerr << "Error: " << msg << std::endl;
}
