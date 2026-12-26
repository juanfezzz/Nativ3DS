#!/bin/sh
# Builds and runs test_pica_effects.cpp (needs the tree build.cmd -Portable leaves, and a Vulkan GPU).
# usage: sh home_menu/test_pica_effects.sh
set -e
cd "$(dirname "$0")/.."
export PATH="$PWD/build/p/llvm/bin:$PATH"
OUT=build/test-pica-effects SDL=build/upstream/SDL3-3.4.0
mkdir -p $OUT/obj
python home_menu/prepare_runtime.py build/upstream/clockwork-master/runtime $OUT/runtime > /dev/null
R=$OUT/runtime/src
for f in $R/video/*.cpp $R/video/gpu/gpu.cpp $R/memory.cpp $R/log.cpp src/host.cpp home_menu/test_pica_effects.cpp; do
    clang++ -std=gnu++20 -O1 -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 \
        -DNTDDI_VERSION=0x0A000002 -I$OUT/runtime/include -I$R -Ihome_menu -Isrc -isystem $SDL/include \
        -c "$f" -o "$OUT/obj/$(basename "$f" .cpp).o" &
done
wait
clang++ -static $OUT/obj/*.o -L$SDL/lib/x64 -lSDL3 -lbcrypt -o $OUT/test.exe
cp $SDL/lib/x64/SDL3.dll $OUT/
cd $OUT && ./test.exe
