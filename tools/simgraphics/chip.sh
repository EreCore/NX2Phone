#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds the imitated graphics chip for the simulator (Mesa's drm-shim for nouveau).
# Project maintainer: EreCore (Dean Schroeder)
#   chip.sh        once, after "fetch.py console"
# With it the whole graphics driver of the console runs in the simulator: Zink and NVK with the shader compiler.
# The chip takes everything and draws nothing, so the pictures stay black. What is checked this way is whether
# the driver can handle each shader and each call of SurfaceFlinger.
set -euo pipefail
Q=${NX2P_OUNCEVK_SRC:-$(cd "$(dirname "$0")/../.." && pwd)/external/sources/ouncevk-20261123.1.tar.gz}
Z=$Q/external/tools/mesa-arm64-console
T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr}
D=$Z/usr/lib/aarch64-linux-gnu
[ -e "$D/libvulkan_nouveau.so" ] || { echo "first tools/simgraphics/fetch.py console" >&2; exit 2; }
[ -e /usr/include/libdrm/drm.h ] && [ -e /usr/include/xf86drm.h ] || { echo "the headers of libdrm are missing" >&2; exit 2; }
u=$(mktemp -d); trap 'rm -rf "$u"' EXIT
tar xzf "$Q" -C "$u" --strip-components=1 --wildcards '*/src/util/*' '*/src/c11/*' '*/src/drm-shim/*' '*/src/nouveau/*' '*/include/*' '*/VERSION'
mkdir "$u/include"; cp /usr/include/xf86drm.h "$u/include/"; cp -r /usr/include/libdrm "$u/include/libdrm"
export PATH=$T/bin:$PATH LD_LIBRARY_PATH=$T/lib
has=(PTHREAD STRUCT_TIMESPEC DLFCN_H SECURE_GETENV LINUX_FUTEX_H MEMFD_CREATE POSIX_MEMALIGN PROGRAM_INVOCATION_NAME SYSCONF
     __BUILTIN_{CLZ,CLZLL,CTZ,EXPECT,FFS,FFSLL,POPCOUNT,POPCOUNTLL,UNREACHABLE,TYPES_COMPATIBLE_P}
     FUNC_ATTRIBUTE_{ALIAS,CONST,FLATTEN,FORMAT,MALLOC,NORETURN,PACKED,PURE,RETURNS_NONNULL,UNUSED,VISIBILITY,WARN_UNUSED_RESULT,WEAK})
f=(-std=gnu11 -O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections -w -D_GNU_SOURCE "${has[@]/#/-DHAVE_}"
   -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 "-DVERSION=\"$(cat "$u/VERSION")\"" "-DPACKAGE_VERSION=\"$(cat "$u/VERSION")\""
   -I"$u/include" -I"$u/include/libdrm")
for d in include src src/util src/nouveau src/nouveau/headers src/nouveau/headers/nvidia/{classes,swref}; do f+=(-I"$u/$d"); done
cd "$u"
aarch64-linux-gnu-gcc "${f[@]}" -shared -o chip.so src/drm-shim/{device,drm_shim}.c src/nouveau/drm-shim/nouveau_noop.c \
  src/util/{anon_file,blob,futex,hash_table,log,memstream,os_file,os_misc,ralloc,set,simple_mtx,strtod,u_call_once,u_debug,u_printf,u_process,vma}.c \
  src/c11/impl/threads_posix.c -Wl,--gc-sections -Wl,--no-undefined -Wl,--allow-shlib-undefined "$D/libdrm.so.2" -ldl -lpthread -lm
mkdir -p "$Z/chip"; cp chip.so "$Z/chip/chip.so"
printf '{"file_format_version": "1.0.1", "ICD": {"library_path": "%s", "api_version": "1.4.354"}}\n' "$D/libvulkan_nouveau.so" > "$Z/chip/nvk.json"
echo "done: $Z/chip"
