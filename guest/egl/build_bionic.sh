#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build freestanding bionic-compatible AArch64 EGL/GLES guest libraries.
# Project maintainer: EreCore (Dean Schroeder)
set -euo pipefail

SRC_DIR=$(cd "$(dirname "$0")" && pwd)
OUT_DIR=${1:-"$PWD"}
Q=$(cd "$(dirname "$0")/../.." && pwd)
CC=${AARCH64_CC:-"$Q/external/toolchain/host/usr/bin/aarch64-linux-gnu-gcc"}
GCC_INC=$("$CC" -print-file-name=include)

mkdir -p "$OUT_DIR"
STUB_DIR=$(mktemp -d)
trap 'rm -rf "$STUB_DIR"' EXIT

CFLAGS=(
	-std=c11 -O2 -fPIC -fvisibility=hidden -ffreestanding
	-fno-stack-protector -mno-outline-atomics
	-nostdinc -isystem "$GCC_INC" -I"$SRC_DIR/bionic_inc"
	-DNX2_EGL_BIONIC=1
	-Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing
	-Werror=implicit-function-declaration -Werror=return-type
	-Werror=unused-result -Werror=format
)

LDFLAGS_COMMON=(
	-nostdlib -shared
	-Wl,--hash-style=both
	-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384
	-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack
	-Wl,--no-undefined
)

# 1. Link-time unversioned bionic libc.so stub (staging dir only, never shipped)
"$CC" -O2 -fPIC -ffreestanding -fno-builtin -nostdinc -nostdlib -shared \
	-Wl,-soname,libc.so -Wl,--hash-style=both \
	-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 \
	"$SRC_DIR/bionic_libc_stub.c" -o "$STUB_DIR/libc.so"

# 2. libGLESv2_nx2.so (shared GLES2/3 bridge + GLSL tokenizer rewriter)
"$CC" "${CFLAGS[@]}" "${LDFLAGS_COMMON[@]}" \
	-Wl,-soname,libGLESv2_nx2.so \
	"$SRC_DIR/nx2_glesv2.c" "$SRC_DIR/nx2_glsl_rewrite.c" \
	-L"$STUB_DIR" -Wl,--no-as-needed -lc \
	-o "$OUT_DIR/libGLESv2_nx2.so"

# 3. libEGL_nx2.so (EGL 1.5 + native windows + Gralloc EGLImage + fences)
"$CC" "${CFLAGS[@]}" "${LDFLAGS_COMMON[@]}" \
	-Wl,-soname,libEGL_nx2.so \
	-Wl,--enable-new-dtags -Wl,-rpath,'$ORIGIN' \
	"$SRC_DIR/nx2_egl.c" \
	-L"$OUT_DIR" -L"$STUB_DIR" -Wl,--no-as-needed -lGLESv2_nx2 -lc \
	-o "$OUT_DIR/libEGL_nx2.so"

# 4. libGLESv1_CM_nx2.so (GLES 1.1 CM forwarding stateful calls to libGLESv2_nx2)
"$CC" "${CFLAGS[@]}" "${LDFLAGS_COMMON[@]}" \
	-Wl,-soname,libGLESv1_CM_nx2.so \
	-Wl,--enable-new-dtags -Wl,-rpath,'$ORIGIN' \
	"$SRC_DIR/nx2_glesv1_cm.c" \
	-L"$OUT_DIR" -L"$STUB_DIR" -Wl,--no-as-needed -lGLESv2_nx2 -lc \
	-o "$OUT_DIR/libGLESv1_CM_nx2.so"
