#!/bin/bash
# Build demo/engine.wasm. Needs: pip install ziglang==0.17.1
set -eu
cd "$(dirname "$0")/.."
python3 -m ziglang c++ -target wasm32-wasi -mexec-model=reactor -std=c++20 -O3 \
    -fno-exceptions -fno-rtti -Wl,--strip-all -Iinclude -Ibench \
    demo/engine.cpp -o demo/engine.wasm
ls -l demo/engine.wasm
