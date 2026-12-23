#include "mcp/server.hpp"
#include <cstdio>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <io.h>
#define BC_DUP _dup
#define BC_DUP2 _dup2
#define BC_FDOPEN _fdopen
#else
#include <unistd.h>
#define BC_DUP dup
#define BC_DUP2 dup2
#define BC_FDOPEN fdopen
#endif

// BoringCodeMCP <project.bcproj> [--write]: an MCP server on stdin and stdout
int main(int argc, char* argv[]) {
    std::string path;
    bool writable = false;
    for (int i = 1; i < argc; i++) {
        const std::string arg = argv[i];
        if (arg == "--write") writable = true;
        else if (path.empty()) path = arg;
        else path.clear(), i = argc;
    }
    if (path.empty()) {
        std::cerr << "Usage: BoringCodeMCP <project.bcproj> [--write]\n"
            "  Serves the project to an AI agent over MCP (stdio). It can only read it, unless --write is given" << std::endl;
        return 1;
    }

    // The analysis prints progress to stdout, which must carry nothing but the protocol. The protocol gets
    // a copy of the real stdout, and everything else goes to stderr
    std::fflush(stdout);
    FILE* out = BC_FDOPEN(BC_DUP(1), "w");
    BC_DUP2(2, 1);
    if (!out) return 2;

    BCMcpServer server(path, writable);
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        const std::string answer = server.handle(line);
        if (answer.empty()) continue;
        std::fputs(answer.c_str(), out);
        std::fputc('\n', out);
        std::fflush(out);
    }
    return 0;
}
