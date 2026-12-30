#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compiles the key service (KeyMint 4) for the phone: the software version of AOSP from
# system/keymaster, unchanged. On a phone the manufacturer supplies it, together with a part of the
# processor that is shielded. That does not exist here: keys are as safe as the process itself,
# and the service says so (SecurityLevel SOFTWARE). Without it keystore2 does not start.
# Project maintainer: EreCore (Dean Schroeder)
#   tools/bionic/keys.sh [target folder, default build-bionic]   after services.sh
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); S=${NX2P_SOURCES:-$Q/external}
W=$S/tools H=$S/android_hardware_interfaces K=$S/android_system_keymaster B=$S/tools/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
Z=${1:-$Q/build-bionic}; mkdir -p "$Z/keymint/obj" "$Z/vendor/bin/hw" "$Z/vendor/lib64" "$Z/vendor/etc/init" "$Z/vendor/etc/vintf/manifest"; Z=$(cd "$Z" && pwd); G=$Z/keymint/gen
for d in "$K/ng" "$S/android_system_libcppbor/src" "$S/android_external_boringssl/include" "$S/android_hardware_libhardware" "$S/package/system/lib64"; do
  [ -d "$d" ] || { echo "missing: $d" >&2; exit 2; }; done

# ---- interfaces, frozen versions
api() { echo "$H/security/$1/aidl/aidl_api/android.hardware.security.$1/$2"; }
M4=$(api keymint 4) R3=$(api rkp 3) C1=$(api secureclock 1) T1=$(api sharedsecret 1)
create() { find "$1" -name '*.aidl' | sort | xargs "$W/build-tools/aidl" --lang=ndk --structured --stability=vintf --min_sdk_version=37 \
  --version "$2" --hash "$(tail -1 "$1/.hash")" -I "$1" -I "$C1" -I "$R3" -h "$G/include" -o "$G/src"; }
rm -rf "$G"; mkdir -p "$G/include" "$G/src"
create "$C1" 1; create "$R3" 3; create "$T1" 1; create "$M4" 4

inc=(-I"$G/include" -I"$K/include" -I"$K/ng/include" -I"$K/ng" -I"$K" -I"$S/android_system_libcppbor/include/cppbor" -I"$S/android_system_libcppbor/include"
     -I"$S/android_external_boringssl/include" -I"$S/android_hardware_libhardware/include_all" -I"$S/android_hardware_libhardware/include"
     -I"$S/android_frameworks_native/libs/binder/ndk/include_platform" -I"$S/android_frameworks_native/libs/binder/ndk/include_cpp"
     -I"$S/android_system_core/libcutils/include" -I"$S/android_system_core/libutils/include" -I"$S/android_system_core/libsystem/include"
     -I"$S/android_system_libbase/include" -I"$S/android_system_logging/liblog/include")
hard=(-O2 -fPIC -Wall -Wno-unused-parameter -Wno-nullability-completeness -mcpu=cortex-a78c+crypto -mno-outline-atomics -fno-emulated-tls -DKEYMASTER_NAME_TAGS
      -ffile-prefix-map="$Q"=. -ffile-prefix-map="$HOME"=~ -D__ANDROID_VENDOR__ -D__ANDROID_VNDK__)
list() { local p=$1; shift; for f in "$@"; do echo "$p/$f"; done; }
q=($(list "$K/android_keymaster" android_keymaster.cpp android_keymaster_messages.cpp android_keymaster_utils.cpp authorization_set.cpp \
       keymaster_enforcement.cpp keymaster_tags.cpp logger.cpp operation.cpp operation_table.cpp pure_soft_secure_key_storage.cpp \
       remote_provisioning_utils.cpp serializable.cpp keymaster_configuration.cpp)
   $(list "$K/key_blob_utils" auth_encrypted_key_blob.cpp integrity_assured_key_blob.cpp ocb.c ocb_utils.cpp software_keyblobs.cpp)
   $(list "$K/km_openssl" aes_key.cpp aes_operation.cpp asymmetric_key.cpp asymmetric_key_factory.cpp attestation_record.cpp attestation_utils.cpp \
       block_cipher_operation.cpp certificate_utils.cpp ckdf.cpp curve25519_key.cpp ec_key.cpp ec_key_factory.cpp ecdh_operation.cpp ecdsa_operation.cpp \
       ecies_kem.cpp hkdf.cpp hmac.cpp hmac_key.cpp hmac_operation.cpp iso18033kdf.cpp kdf.cpp nist_curve_key_exchange.cpp openssl_err.cpp \
       openssl_utils.cpp rsa_key.cpp rsa_key_factory.cpp rsa_operation.cpp software_random_source.cpp symmetric_key.cpp triple_des_key.cpp \
       triple_des_operation.cpp wrapped_key.cpp soft_keymaster_enforcement.cpp)
   $(list "$K/contexts" soft_attestation_context.cpp pure_soft_keymaster_context.cpp pure_soft_remote_provisioning_context.cpp soft_keymaster_logger.cpp soft_attestation_cert.cpp)
   $(list "$K/ng" AndroidKeyMintDevice.cpp AndroidKeyMintOperation.cpp AndroidRemotelyProvisionedComponentDevice.cpp AndroidSecureClock.cpp \
       AndroidSharedSecret.cpp KeyMintUtils.cpp)
   "$K/cppcose/cppcose.cpp" $(list "$S/android_system_libcppbor/src" cppbor.cpp cppbor_parse.cpp)
   $(list "$S/android_system_libbase" logging.cpp strings.cpp stringprintf.cpp threads.cpp file.cpp properties.cpp parsebool.cpp posix_strerror_r.cpp)
   "$H/security/keymint/aidl/default/service.cpp" $(find "$G/src" -name '*.cpp' | sort))
o=() errors=0
for f in "${q[@]}"; do
  while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-8}" ]; do wait -n || errors=1; done
  n=$Z/keymint/obj/$(echo "${f#"$S/"}" | sed "s|^$Z/||; s|/|_|g").o; o+=("$n")
  case $f in *.c) "$B/aarch64-linux-android37-clang" -std=c11 "${hard[@]}" "${inc[@]}" -c "$f" -o "$n" & ;;
    *) "$B/aarch64-linux-android37-clang++" -std=c++23 "${hard[@]}" "${inc[@]}" -c "$f" -o "$n" & ;; esac
done
while [ "$(jobs -rp | wc -l)" -gt 0 ]; do wait -n || errors=1; done
[ $errors = 0 ] || { echo "Compiling failed" >&2; exit 1; }
L=$S/package/system/lib64
"$B/aarch64-linux-android37-clang++" -Wl,-z,max-page-size=16384 -Wl,-z,relro -Wl,-z,now -Wl,--no-undefined -static-libstdc++ -pie \
  -o "$Z/vendor/bin/hw/vendor.nx2.security.keymint-service" "${o[@]}" "$L/libbinder_ndk.so" "$L/libcrypto.so" -llog -Wl,--allow-shlib-undefined
"$B/llvm-strip" --strip-debug "$Z/vendor/bin/hw/vendor.nx2.security.keymint-service"
cp "$Q/guest/keymint/nx2_keymint.rc" "$Z/vendor/etc/init/"; cp "$Q/guest/keymint/nx2_keymint.xml" "$Z/vendor/etc/vintf/manifest/"
cp "$L/libcrypto.so" "$Z/vendor/lib64/"   # from the package: /vendor does not see the library of the system
stat -c '%n  %s Bytes' "$Z/vendor/bin/hw/vendor.nx2.security.keymint-service"
