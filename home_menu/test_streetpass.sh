#!/bin/sh
# Builds and runs test_streetpass.cpp: no network, no console data. usage: sh home_menu/test_streetpass.sh
set -e
cd "$(dirname "$0")/.."
OUT=build/test-streetpass R=build/home-menu/home_menu/runtime
rm -rf $OUT; mkdir -p $OUT
build/p/llvm/bin/clang++ -std=gnu++20 -O1 -static -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 \
    -I$R/include -I$R/src -Ihome_menu home_menu/streetpass.cpp home_menu/test_streetpass.cpp \
    -lbcrypt -o $OUT/test.exe
$OUT/test.exe $OUT 2> $OUT/log.txt
