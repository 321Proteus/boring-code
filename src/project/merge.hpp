#pragma once

#include "project/project.hpp"
#include <string>

// What importing a trace did to a project
struct BCImportStats {
    int64_t trace_id = 0;

    size_t basic_blocks = 0;        // in the new trace
    size_t basic_blocks_shared = 0; // of those, already known
    size_t blocks = 0;              // used by the new trace
    size_t blocks_shared = 0;       // of those, already known (one that had to be split counts, as the first piece keeps it)
    size_t blocks_new = 0;
    size_t blocks_split = 0;        // blocks of the project that the new trace does not run through whole
    size_t loops = 0;
    size_t loops_shared = 0;
    size_t loops_new = 0;
    size_t files_referenced = 0;    // module files this trace brought that the project only refers to, not holds
    size_t files_same_image = 0;    // module files of the trace that are other files than the project's, with the same image
    size_t syscalls = 0;
    size_t exceptions = 0;
};

// Adds the trace in the file to the project, which is written again. Code is matched by module file and offset,
// so that the same code of another run is the same object. A module file is the project's if it is the same file or
// has the same image (see image_crc), so the program may also be a copy with another signature, overlay or symbols. Blocks are split where the new trace runs
// through them differently, and everything of the older traces is brought up to date. Failures leave the project as it was
BCImportStats import_trace(BCProject& project, const std::string& path, BCStatusViewModel& sv);

// Checks that a trace of a project runs exactly what is in the trace file: the same code, syscalls and
// exceptions, in the same order on every thread. Returns what differs first, or nothing if it is the same
std::string verify_trace(const BCDatabase& shown, const std::string& path, BCStatusViewModel& sv);
