#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compiles our services and drivers for the phone, without its large source tree:
# allocator, mapper, composer (guest/gralloc, guest/composer), battery, power and sound (guest/hal) and EGL (guest/egl).
# Project maintainer: EreCore (Dean Schroeder)
#   tools/bionic/services.sh [target folder, default build-bionic]
# Needs the NDK r30 (ndk/) and the build tools 37 (build-tools/) of Google in external/tools.
# The C++ runtime and the interfaces are a fixed part of each program: those of the system have
# other names (std::__1 instead of std::__ndk1), so only C goes outside (libbinder_ndk).
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
S=${NX2P_SOURCES:-$Q/external}
W=$S/tools H=$S/android_hardware_interfaces
Z=${1:-$Q/build-bionic}; mkdir -p "$Z"; Z=$(cd "$Z" && pwd)
B=$W/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
[ -x "$B/aarch64-linux-android37-clang++" ] && [ -x "$W/build-tools/aidl" ] || { echo "NDK or aidl is missing in $W" >&2; exit 2; }

# ---- interfaces: frozen versions, the same as in the system
api() { echo "$H/$1/aidl_api/$2/$3"; }
C2=$(api common/aidl android.hardware.common 2)
F1=$(api common/fmq/aidl android.hardware.common.fmq 1)
D1=$(api drm/common/aidl android.hardware.drm.common 1)
G7=$(api graphics/common/aidl android.hardware.graphics.common 7)
A3=$(api graphics/allocator/aidl android.hardware.graphics.allocator 3)
K5=$(api graphics/composer/aidl android.hardware.graphics.composer3 5)
G5=$(api health/aidl android.hardware.health 5)
S3=$(api sensors/aidl android.hardware.sensors 3)
P7=$(api power/aidl android.hardware.power 7)
M=$S/android_system_hardware_interfaces/media/aidl_api   # from Google, branch android17-release
T5=$M/android.media.audio.common.types/5 R2=$M/android.media.audio.eraser.types/2
A5=$(api audio/aidl android.hardware.audio.common 5)
U4=$(api audio/aidl android.hardware.audio.core 4)
X4=$(api audio/aidl android.hardware.audio.effect 4)
O4=$(api audio/aidl android.hardware.audio.core.sounddose 4)
create() {   # <folder> <version> [store]
  local d=$1 v=$2
  [ -d "$d" ] || { echo "interface is missing: $d" >&2; exit 1; }
  find "$d" -name '*.aidl' | sort | xargs "$W/build-tools/aidl" --lang=ndk --structured --stability=vintf --min_sdk_version=37 \
    --version "$v" --hash "$(tail -1 "$d/.hash")" -I "$d" -I "$C2" -I "$F1" -I "$D1" -I "$G7" -I "$A3" -I "$T5" -I "$R2" -I "$A5" -I "$X4" -I "$O4" -h "$Z/gen/include" -o "$Z/gen/${3:-src}"
}
rm -rf "$Z/gen"; mkdir -p "$Z"/{gen/include,gen/src,gen/ton,obj,vendor/bin/hw,vendor/lib64/hw,vendor/lib64/egl,vendor/etc/init,vendor/etc/permissions,vendor/etc/vintf/manifest}
create "$C2" 2; create "$F1" 1; create "$D1" 1; create "$G7" 7; create "$A3" 3; create "$K5" 5; create "$G5" 5; create "$P7" 7
# sound has many interfaces, and only one service needs them
create "$S3" 3 ton; create "$T5" 5 ton; create "$R2" 2 ton; create "$A5" 5 ton; create "$X4" 4 ton; create "$O4" 4 ton; create "$U4" 4 ton

# the interface of the module service is not frozen, it belongs to this version of the system
A=$S/android_system_apex/apexd/aidl; mkdir -p "$Z/gen/apex"
"$W/build-tools/aidl" --lang=ndk --min_sdk_version=37 -I "$A" -h "$Z/gen/include" -o "$Z/gen/apex" "$A"/android/apex/*.aidl

inc=(-I"$Z/gen/include" -I"$Q/common" -I"$S/android_system_libfmq/include" -I"$S/android_system_libfmq/base"
     -I"$S/android_frameworks_native/libs/binder/ndk/include_platform" -I"$S/android_frameworks_native/libs/binder/ndk/include_cpp"
     -I"$H/common/support/include" -I"$H/graphics/composer/aidl/include" -I"$H/graphics/mapper/stable-c/include"
     -I"$S/android_system_core/libcutils/include" -I"$S/android_system_core/libutils/include" -I"$S/android_system_core/libsystem/include"
     -I"$S/android_system_core/property_service/libpropertyinfoparser/include" -I"$S/android_system_core/property_service/libpropertyinfoserializer/include"
     -I"$S/android_system_libbase/include" -I"$S/android_system_logging/liblog/include" -I"$S/android_frameworks_native/libs/arect/include" -I"$S/android_frameworks_native/libs/nativebase/include")
hard=(-O2 -fPIC -Wall -Wextra -Wno-unused-parameter -Werror=return-type -mcpu=cortex-a78c+crypto -mno-outline-atomics -fno-emulated-tls
      -ffile-prefix-map="$Q"=. -ffile-prefix-map="$HOME"=~ -D__ANDROID_VENDOR__ -D__ANDROID_VNDK__)
ld=(-Wl,-z,max-page-size=16384 -Wl,-z,relro -Wl,-z,now -Wl,--no-undefined -static-libstdc++)
cc() { "$B/aarch64-linux-android37-clang" -std=c11 "${hard[@]}" "${inc[@]}" "$@"; }
cxx() { "$B/aarch64-linux-android37-clang++" -std=c++23 "${hard[@]}" "${inc[@]}" "$@"; }

# ---- compile, several at the same time
object() { echo "$Z/obj/$(echo "${1#"$Q/"}" | sed "s|^$Z/||; s|^$S/||; s|/|_|g").o"; }
sources=()
while IFS= read -r f; do sources+=("$f"); done < <(find "$Z/gen/src" -name '*.cpp' | sort)
gen=("${sources[@]}")
sound=(); while IFS= read -r f; do sound+=("$f"); done < <(find "$Z/gen/ton" -name '*.cpp' | sort)
sound+=("$S/android_system_libfmq/EventFlag.cpp" "$S/android_system_libfmq/FmqInternal.cpp"); sources+=("${sound[@]}")
module=("$Z"/gen/apex/aidl/android/apex/*.cpp); [ -e "${module[0]}" ] || module=($(find "$Z/gen/apex" -name '*.cpp'))
sources+=("${module[@]}")
gralloc=("$Q"/guest/gralloc/core/*.c)
grip=("$H/common/support/NativeHandle.cpp" "$S/android_system_core/libcutils/native_handle.cpp")   # there is no libcutils for vendor services
sources+=("${gralloc[@]}" "$Q/guest/composer/core/nx2_composer_core.c" "$Q"/guest/gralloc/hal/*.cpp "$Q/guest/composer/hal/composer_service.cpp" "$Q"/guest/hal/*.cpp
          "${grip[@]}")
base=("$S"/android_system_libbase/{logging,strings,stringprintf,threads,file,properties,parsebool,posix_strerror_r}.cpp)   # LOG and CHECK
sources+=("${base[@]}")
E=$S/android_system_core/property_service   # list of the properties, as init writes it
own=("$E"/libpropertyinfoparser/property_info_parser.cpp "$E"/libpropertyinfoserializer/{property_info_file,property_info_serializer,trie_builder,trie_serializer}.cpp)
sources+=("${own[@]}" "$Q"/guest/start/{nx2start,nx2apex,nx2wrap,nx2bpf}.cpp)
errors=0
for f in "${sources[@]}"; do
  while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-8}" ]; do wait -n || errors=1; done
  o=$(object "$f")
  case $f in *.c) cc -c "$f" -o "$o" & ;; *) cxx -c "$f" -o "$o" & ;; esac
done
while [ "$(jobs -rp | wc -l)" -gt 0 ]; do wait -n || errors=1; done
[ $errors = 0 ] || { echo "Compiling failed" >&2; exit 1; }
os() { for f in "$@"; do object "$f"; done; }

# ---- link. libbinder_ndk comes from the system, the NDK does not know its functions for services
L=$S/package/system/lib64
[ -e "$L/libbinder_ndk.so" ] || { echo "libbinder_ndk.so of the package is missing in $L" >&2; exit 1; }
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/hw/vendor.nx2.graphics.allocator-service" $(os "${gen[@]}" "${gralloc[@]}" "$Q/guest/gralloc/hal/allocator_service.cpp" \
  "${grip[@]}") "$L/libbinder_ndk.so" -llog -Wl,--allow-shlib-undefined
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/hw/vendor.nx2.graphics.composer-service" $(os "${gen[@]}" "$Q/guest/composer/core/nx2_composer_core.c" \
  "$Q/guest/composer/hal/composer_service.cpp" "${grip[@]}" "${base[@]}") "$L/libbinder_ndk.so" -llog -Wl,--allow-shlib-undefined
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/hw/vendor.nx2.hal-service" $(os "${gen[@]}" "${sound[@]}" "$Q"/guest/hal/*.cpp "${grip[@]}" "${base[@]}") \
  "$L/libbinder_ndk.so" -llog -Wl,--allow-shlib-undefined
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/nx2start" $(os "$Q/guest/start/nx2start.cpp" "${own[@]}" "${base[@]}") \
  "$S/package/apex/com.android.runtime/lib64/bionic/libc.so" -llog -Wl,--allow-shlib-undefined
# runs before the module with the loader is there: with the loader and the libc that init uses as well
cxx "${ld[@]}" -pie -Wl,-dynamic-linker,/system/bin/bootstrap/linker64 -Wl,-rpath,/system/lib64/bootstrap -o "$Z/vendor/bin/nx2apex" \
  $(os "$Q/guest/start/nx2apex.cpp" "${module[@]}") "$L/libbinder_ndk.so" -Wl,--allow-shlib-undefined
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/nx2wrap" $(os "$Q/guest/start/nx2wrap.cpp")
cxx "${ld[@]}" -pie -o "$Z/vendor/bin/nx2bpf" $(os "$Q/guest/start/nx2bpf.cpp")
cxx "${ld[@]}" -shared -Wl,-soname,mapper.nx2.so -Wl,--version-script="$Q/guest/gralloc/hal/mapper_nx2.map.txt" -o "$Z/vendor/lib64/hw/mapper.nx2.so" \
  $(os "${gralloc[@]}" "$Q/guest/gralloc/hal/mapper_nx2.cpp") -llog
"$Q/guest/egl/build_bionic.sh" "$Z/egl" >/dev/null
cp "$Z"/egl/lib{EGL,GLESv1_CM,GLESv2}_nx2.so "$Z/vendor/lib64/egl/"
cp "$Q"/guest/gralloc/hal/nx2_allocator.rc "$Q"/guest/composer/hal/nx2_composer.rc "$Q"/guest/hal/nx2_hal.rc "$Z/vendor/etc/init/"
cp "$Q"/guest/start/{manifest,compatibility_matrix}.xml "$Z/vendor/etc/vintf/"
cp "$Q/guest/start/build.prop" "$Z/vendor/build.prop"
cp "$Q"/guest/gralloc/hal/nx2_{allocator,mapper}.xml "$Q"/guest/composer/hal/nx2_composer.xml "$Q"/guest/hal/nx2_hal.xml "$Z/vendor/etc/vintf/manifest/"
cp "$Q"/guest/hal/nx2_features.xml "$Z/vendor/etc/permissions/"
"$B/llvm-strip" --strip-debug "$Z"/vendor/bin/nx2{start,apex,wrap,bpf} "$Z"/vendor/bin/hw/* "$Z"/vendor/lib64/hw/*.so
find "$Z/vendor" -type f -printf '%P  %s Bytes\n' | sort
