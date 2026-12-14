#!/bin/bash
set -e

if [[ -z "$1" ]]; then
    echo "Usage: ./build.sh <preset> [--rebuild]"
    echo "Presets: linux-x64, linux-x86"
    exit 1
fi

PRESET=$1

if [[ "$2" == "--rebuild" ]]; then
    echo "Removing old build directory"
    rm -rf build/$PRESET
fi

DYNAMORIO_PATH=/opt/dynamorio/cmake
DRMEMORY_PATH=/opt/drmemory/drmf

cmake --preset $PRESET -DDynamoRIO_DIR=$DYNAMORIO_PATH -DDrMemoryFramework_DIR=$DRMEMORY_PATH ${TRITON_ROOT:+-DTRITON_ROOT=$TRITON_ROOT}
cmake --build build/$PRESET --parallel $(nproc)

echo "Updating .clangd..."
cp .clangd_template .clangd
echo "  CompilationDatabase: build/$PRESET" >> .clangd