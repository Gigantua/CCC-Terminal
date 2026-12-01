#!/bin/sh
# Builds SwiftShader's Vulkan driver (a CPU renderer by Google, Apache-2.0) into bin/: libvk_swiftshader.so and
# vk_swiftshader_icd.json. ccc uses it when no GPU driver works and Mesa's lavapipe is not installed.
# Needs git, cmake, a C++17 compiler and the libxcb headers; compiles the bundled LLVM, so it takes a while.
# Ship bin/swiftshader-LICENSE.txt along with the library (Apache-2.0, section 4).
set -e
cd "$(dirname "$0")"
commit=391ec386e00f0918de2aff8841419bda24cdbf71
src=obj/swiftshader
build=obj/swiftshader-build
if [ ! -d "$src/.git" ]; then
    git init -q "$src"
    git -C "$src" remote add origin https://github.com/google/swiftshader.git
fi
if [ "$(git -C "$src" rev-parse -q --verify HEAD 2>/dev/null)" != "$commit" ]; then
    git -C "$src" fetch -q --depth 1 origin "$commit"
    git -C "$src" checkout -q --detach "$commit"
fi
generator=
command -v ninja > /dev/null && generator=-GNinja
cmake -S "$src" -B "$build" $generator -DCMAKE_BUILD_TYPE=Release \
    -DSWIFTSHADER_BUILD_TESTS=OFF -DSWIFTSHADER_BUILD_BENCHMARKS=OFF -DSWIFTSHADER_BUILD_PVR=OFF \
    -DSWIFTSHADER_BUILD_WSI_XCB=ON -DSWIFTSHADER_BUILD_WSI_WAYLAND=OFF -DSWIFTSHADER_WARNINGS_AS_ERRORS=OFF > /dev/null
cmake --build "$build" --target vk_swiftshader --parallel "$(nproc 2>/dev/null || echo 4)"
mkdir -p bin
cp "$build/libvk_swiftshader.so" bin/
# library_path is relative to the manifest, so both files can move together.
cat > bin/vk_swiftshader_icd.json << 'EOF'
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "./libvk_swiftshader.so",
        "api_version": "1.3.0"
    }
}
EOF
cp "$src/LICENSE.txt" bin/swiftshader-LICENSE.txt
echo "bin/libvk_swiftshader.so, bin/vk_swiftshader_icd.json"
