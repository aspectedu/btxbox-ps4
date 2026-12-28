#!/usr/bin/env bash
# Compila out/btxbox.elf y out/btprueba.elf.
# Probado en Windows con Git Bash y LLVM 18.1.8. No hace falta instalar el SDK:
# se descarga en deps/.
#   LLVM_BIN=/ruta/a/llvm/bin ./build.sh
set -euo pipefail
cd "$(dirname "$0")"
ROOT=$(pwd -W 2>/dev/null || pwd)
EXE=""
case "$(uname -s)" in MINGW*|MSYS*) EXE=.exe ;; esac
: "${LLVM_BIN:?define LLVM_BIN con la carpeta bin de LLVM (clang y ld.lld)}"
CC="$LLVM_BIN/clang$EXE"
LD="$LLVM_BIN/ld.lld$EXE"

SDK_CRT_COMMIT=ec404898c2829712d9b774cbf5ee6ad5c388a949   # incluye firmware 14.02
BTSTACK_COMMIT=80847419689c627717684551d3dde0e8c47299cf

mkdir -p deps out
if [ ! -d deps/sdk ]; then
    curl -fsSL -o deps/sdk.zip https://github.com/ps4-payload-dev/sdk/releases/download/v0.9/ps4-payload-sdk.zip
    unzip -q deps/sdk.zip -d deps/sdk
fi
if [ ! -f deps/sdk-src/crt/kernel.c ]; then
    mkdir -p deps/sdk-src
    curl -fsSL "https://github.com/ps4-payload-dev/sdk/archive/$SDK_CRT_COMMIT.tar.gz" \
        | tar xz -C deps/sdk-src --strip-components=1 --wildcards '*/crt/*'
fi
if [ ! -f deps/btstack/src/hci.c ]; then
    mkdir -p deps/btstack
    curl -fsSL "https://github.com/bluekitchen/btstack/archive/$BTSTACK_COMMIT.tar.gz" \
        | tar xz -C deps/btstack --strip-components=1 --wildcards '*/src/*' '*/platform/posix/*' \
              '*/3rd-party/micro-ecc/*' '*/3rd-party/rijndael/*' '*/LICENSE'
fi

# arreglo de btxbox: sin esto el programa se cae al apagar el mando
if ! grep -q btxbox deps/btstack/src/ble/att_dispatch.c; then
    patch -d deps/btstack -p1 < patches/btstack-disconnect.patch
fi

SDK=$ROOT/deps/sdk/ps4-payload-sdk
LIB=$SDK/target/lib
S=$ROOT/deps/btstack
rm -rf out/obj; mkdir -p out/obj/crt out/obj/bt

# Codigo de arranque (mismas opciones que crt/Makefile del SDK)
for n in crt klog kernel rtld patch mdbg nid; do
    "$CC" -c -ffreestanding -fno-builtin -nostdlib -fPIC -target x86_64-scei-ps4 -fno-plt \
        -fno-stack-protector -fvisibility-nodllstorageclass=default -Wall -Werror -O1 \
        -o "out/obj/crt/$n.o" "deps/sdk-src/crt/$n.c"
done
"$LD" -m elf_x86_64 -r -o "$LIB/crt1.o" out/obj/crt/{crt,klog,kernel,rtld,patch,mdbg,nid}.o

CFLAGS=(-target x86_64-scie-ps4 -fvisibility-nodllstorageclass=default -isysroot "$SDK"
    -isystem "$SDK/target/include" -fno-stack-protector -fno-plt -femulated-tls -std=gnu11 -O2
    "-ffile-prefix-map=$ROOT/=")    # sin rutas de tu PC en el binario
BTINC=(-Isrc -Ic4f -I"$S/src" -I"$S/src/ble" -I"$S/src/ble/gatt-service" -I"$S/platform/posix"
    -I"$S/3rd-party/micro-ecc" -I"$S/3rd-party/rijndael")
LDEND=(-m elf_x86_64 -pie "-T$SDK/ldscripts/elf_x86_64.x" --eh-frame-hdr -z max-page-size=0x4000)

SRC=(src/btxbox.c c4f/vda.c c4f/klog_line.c c4f/feedback.c)
for n in ad_parser btstack_crypto btstack_linked_list btstack_memory btstack_memory_pool btstack_run_loop \
         btstack_run_loop_base btstack_util btstack_tlv btstack_hid btstack_hid_parser hci hci_cmd hci_event \
         hci_dump hci_event_builder l2cap l2cap_signaling ble/att_db ble/att_db_util ble/att_dispatch \
         ble/att_server ble/gatt_client ble/le_device_db_tlv ble/sm ble/gatt-service/hids_host; do
    SRC+=("$S/src/$n.c")
done
SRC+=("$S/platform/posix/btstack_run_loop_posix.c" "$S/platform/posix/btstack_tlv_posix.c"
      "$S/3rd-party/micro-ecc/uECC.c" "$S/3rd-party/rijndael/rijndael.c")
for f in "${SRC[@]}"; do
    "$CC" "${CFLAGS[@]}" "${BTINC[@]}" -c "$f" -o "out/obj/bt/$(basename "$f" .c).o"
done
"$LD" -L "$LIB" -lc out/obj/bt/*.o -lScePad -lSceUserService -ldl -lpthread "$LIB/crt1.o" \
    -lkernel_web -lSceLibcInternal -lSceNet "${LDEND[@]}" -o out/btxbox.elf

"$CC" "${CFLAGS[@]}" -Wall -Wextra -c tools/btprueba.c -o out/obj/btprueba.o
"$LD" -L "$LIB" -lc out/obj/btprueba.o -ldl "$LIB/crt1.o" -lkernel_web -lSceLibcInternal -lSceNet \
    "${LDEND[@]}" -o out/btprueba.elf
ls -l out/*.elf
