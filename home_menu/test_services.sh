#!/bin/sh
# Builds and runs test_tls_client.cpp and test_services.cpp against `openssl s_server` on this PC, with an
# authority made for it: no network. Needs the tree build.cmd -Portable leaves and openssl (Git has one).
# usage: sh home_menu/test_services.sh
set -e
cd "$(dirname "$0")/.."
OUT=build/test-tls PORT=24899 R=build/home-menu/home_menu/runtime
export MSYS2_ARG_CONV_EXCL='/CN='
CXX="build/p/llvm/bin/clang++ -std=gnu++20 -O1 -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000002"
INC="-I$R/include -I$R/src -Ihome_menu -Isrc -isystem build/upstream/SDL3-3.4.0/include"
mkdir -p $OUT/obj $OUT/dump
$CXX -static -Ihome_menu home_menu/test_tls_client.cpp -o $OUT/test.exe -lws2_32 -lcrypt32 -lsecur32 &
# dlc.cpp asks dump() which program runs: the test's answer
printf '#pragma once\n#include <cstdint>\nuint64_t test_program_id();\nstruct Dump { uint64_t program_id() const { return test_program_id(); } };\ninline Dump dump() { return {}; }\n' > $OUT/dump/dump.h
for f in home_menu/ssl.cpp home_menu/dlc.cpp home_menu/test_services.cpp $R/src/memory.cpp $R/src/log.cpp src/host.cpp; do
    $CXX -iquote $OUT/dump $INC -c $f -o $OUT/obj/$(basename $f .cpp).o &
done
wait
$CXX -static $OUT/obj/*.o -o $OUT/test_services.exe -Lbuild/upstream/SDL3-3.4.0/lib/x64 -lSDL3 -lws2_32 -lcrypt32 -lsecur32 -lbcrypt -ladvapi32
cp build/upstream/SDL3-3.4.0/lib/x64/SDL3.dll $OUT/
cd $OUT
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=Test authority" 2> /dev/null
openssl req -newkey rsa:2048 -nodes -keyout site.key -out site.csr -subj "/CN=console.test" 2> /dev/null
printf 'subjectAltName=DNS:console.test\n' > san.txt
openssl x509 -req -in site.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 30 -extfile san.txt -out site.pem 2> /dev/null
openssl x509 -in ca.pem -outform DER -out ca.der
# text: s_server reads the file in text mode, which ends at a byte 0x1A
python -c "open('big.bin','wb').write(bytes(33+(i*7+(i>>8))%90 for i in range(300000)))"
openssl s_server -accept 127.0.0.1:$PORT -cert site.pem -key site.key -WWW -quiet > server.log 2>&1 &
SERVER=$!
trap 'kill $SERVER' EXIT
sleep 1
./test.exe $PORT ca.der
./test_services.exe $PORT ca.der dlc
