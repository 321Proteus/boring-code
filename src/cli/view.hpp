#pragma once

#include "model/database.hpp"
#include "model/object.hpp"
#include "model/view.hpp"

class ConsoleViewModel :
    public BCTraceViewModel,
    public BCDetailsViewModel,
    public BCStatusViewModel
{
private:
    BCJob job;
public:
    void show_trace(BCDatabase* db) const;

    void show_details(const BCBlock& block) const;
    void show_details(const BCBasicBlock& bb) const;
    void show_details(const BCLoop& loop) const;
    void show_details(const BCSyscall& syscall) const;
    void show_details(const BCException& exception) const;

    void setup_job(const std::string name, uint64_t size);
    void update_job_progress(uint64_t progress);
    void show_error(const std::string& msg);
};
