# boring-code
Ever felt overwhelmed by the CFG complexity when analyzing an obfuscated code trace? My extremely WIP tool is here to help!

## Features
  - Simple and thread-safe trace collection with reasonably low overhead
  - Basic CF compression and restoration by loop collapsing and block adjacency mapping
  - Detailed information and scoring for every analysed block
  - Attaching a binary alongside a trace allows for assembly preview for procedures
  - Fully functional search bar

## Projects
A loaded trace can be saved as a `.bcproj` file (**File > Save as project** in the GUI, `saveproject <path>` in the CLI), which keeps renames and comments. It holds the compacted trace and the traced modules, so the original files are not needed to reopen it. System libraries are only referenced while the copy installed on this machine is the traced one. Once a project exists, changes are written to it immediately.

## To Do
  - Trace diffing
  - Advanced analysis and deobfuscation option
  - Allow to store multiple traces/binaries per project (to implement the previous point)
  - Fix the build system - BoringCode was originally intended to generate traces on Windows and analyze them on Linux and therefore the builds feel chaotic at this point
  - Target BoringCode as an IDA/Ghidra plugin

## Working with AI agents (MCP)
`BoringCodeMCP <project.bcproj> [--write]` serves a project to an AI agent over the [Model Context Protocol](https://modelcontextprotocol.io/) on stdin/stdout. It can read the traces, blocks, loops, code and comments of every trace in the project, and with `--write` it can also rename blocks and write comments. The agent works on the project file by itself, so close it in the GUI first, or give the agent a copy. In the GUI, *Tools > MCP server for AI agents...* shows the command to paste into the agent's settings and *Save a copy for an agent...* makes the copy. The GUI offers to reload the project when an agent changes it.

## Dependencies
  - BoringTool deps:
    - [DynamoRIO](https://dynamorio.org/)
  - BoringCode deps:
    - [Qt6](https://www.qt.io/)
    - [capstone](https://www.capstone-engine.org/)
    - [SQLite](https://sqlite.org/)
    - [nlohmann/json](https://github.com/nlohmann/json)
  - Common deps:
    - [zlib](https://www.zlib.net/)

## Setup and Contribution
BoringCode is built by [CMake](https://cmake.org/) with [Ninja](https://ninja-build.org/) as the generator. By default, the buildscript targets all components at x64, while x86 is only enabled for the tracer.

To build, run `build.(sh/bat) <target> [--rebuild]`, where the target is the desired CMake preset.

NOTE: After configuring and building, the command updates the clangd configuration by copying `.clangd-template` and appending the respective `compilationDatabase` to the config file, which resets the clangd server (in case it didn't refresh automatically, you can use Ctrl+Shift+P > "Restart Language Server" in VS Code). On Windows, it also sets MSVC environmental variables by running the matching `vcvars.bat`. **TL;DR: `.clangd` is not the place for saving configs, `.clangd_template` is!** 

On Linux, dependencies can be quickly fetched by installing `qtcreator` (recommended, but `qt6-base-dev` should be enough), `dynamorio`, `pkgconf`, `libcapstone-dev`, `libsqlite3-dev`, `nlohmann-json` and `zlib` from your favourite package manager.

On Windows, we recommend downloading:
  - Qt using the [community installer](https://www.qt.io/development/download-qt-installer-oss)
  - `pkgconf`, `capstone`, `sqlite3`, `nlohmann-json` and `zlib` from [vcpkg](https://vcpkg.io/) (**Remember to fetch from both `x86-windows` and `x64-windows` triplets!**)
  - DynamoRIO from their [releases page](https://dynamorio.org/page_releases.html)
The default dependency paths are listed as variables in `build.bat` - you can follow or change them to match your real locations.