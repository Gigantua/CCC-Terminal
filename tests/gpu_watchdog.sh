#!/bin/sh
# Builds and runs the GPU watchdog's unit test. Run build.sh first: that makes the shader headers.
set -e
cd "$(dirname "$0")/.."
mkdir -p obj/tests
${CXX:-g++} -std=c++20 -O2 -pthread -Iobj/linux -o obj/tests/gpu_watchdog tests/gpu_watchdog.cpp -ldl "$@"
obj/tests/gpu_watchdog
