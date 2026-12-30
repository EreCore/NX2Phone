#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Shallow-fetch the minimal ART source subset pinned in build-manifest.xml.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

MANIFEST="${REPO_ROOT}/external/package/build-manifest.xml"
DEST_DIR="${PWD}/art-tree"
PATCH_DIR="${REPO_ROOT}/os/patches/art"
JOBS="4"
DRY_RUN="0"
LIST_ONLY="0"

usage() {
	cat <<'EOF'
Usage: partial_tree.sh [options]

Shallow-fetches the minimal repository subset from build-manifest.xml required
to build host dex2oat (x86_64) and target libart (arm64) with Soong.

Options:
  --manifest=PATH   Path to build-manifest.xml
                    (default: <repo>/external/package/build-manifest.xml)
  --dest=DIR        Target directory for the minimal checkout (default: ./art-tree)
  --patches=DIR     Patch directory to apply to <dest>/art
                    (default: <repo>/os/patches/art)
  --jobs=N          Parallel fetch jobs (default: 4)
  --dry-run         Validate manifest entries and print commands without fetching
  --list            Print the curated repository list with purpose and exit
  -h, --help        Show this help message
EOF
}

for arg in "$@"; do
	case "${arg}" in
		--manifest=*)
			MANIFEST="${arg#*=}"
			;;
		--dest=*)
			DEST_DIR="${arg#*=}"
			;;
		--patches=*)
			PATCH_DIR="${arg#*=}"
			;;
		--jobs=*)
			JOBS="${arg#*=}"
			;;
		--dry-run)
			DRY_RUN="1"
			;;
		--list)
			LIST_ONLY="1"
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			echo "ERROR: unknown option: ${arg}" >&2
			usage >&2
			exit 2
			;;
	esac
done

# Format: <manifest-path>|<purpose>
# Curated minimal tree for unbundled host dex2oat + target arm64 libart build.
REPOS=(
	# Build system and generic unbundled ART target config
	"build/make|Make/Kati core rules, envsetup.sh, banchan, aconfig glue"
	"build/soong|Soong build engine (soong_ui.bash) and Go module loaders"
	"build/blueprint|Blueprint meta-build framework used by Soong"
	"build/release|Release build flag definitions (build_flags.scl)"
	"build/pesto|Auxiliary Soong build definitions"
	"device/generic/art|Unbundled minimal ART product configuration"
	"device/generic/arm64|Generic arm64 target architecture product definitions"

	# Host prebuilt toolchains, SDKs, and build tools (linux-x86)
	"prebuilts/build-tools|Prebuilt ninja, ckati, soong_zip, zip2zip, merge_zips, bison, flex"
	"prebuilts/clang/host/linux-x86|Clang/LLVM/LLD compiler for host x86_64 and target arm64"
	"prebuilts/go/linux-x86|Go toolchain to compile Soong and art/build/art.go"
	"prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8|Host glibc sysroot for x86_64 dex2oat"
	"prebuilts/jdk/jdk21|Host JDK for Soong bootstrap and Java stub tools"
	"prebuilts/runtime|Mainline prebuilt stubs/SDKs for unbundled ART builds"
	"prebuilts/rust|Rust prebuilt support files for aconfig/Soong"
	"prebuilts/rust-toolchain/linux-x86|Rust host compiler binaries for aconfig codegen"
	"prebuilts/module_sdk/StatsD|libstatssocket/libstatspull stubs for target libart"
	"prebuilts/module_sdk/conscrypt|Conscrypt stubs referenced by art/build/Android.bp"
	"prebuilts/misc|Prebuilt host helper binaries"
	"prebuilts/clang-tools|Clang tooling and header ABI helpers referenced by Soong"
	"prebuilts/ndk|NDK headers referenced by libbase and target runtime"
	"prebuilts/abi-dumps/ndk|NDK ABI reference dumps referenced by Soong"
	"prebuilts/sdk|Prebuilt API tracking files required by Soong java_sdk_library modules"

	# ART, C library, core library flags, JNI headers
	"art|ART runtime (libart), optimizing compiler, dex2oat, libartbase, libdexfile, sigchain"
	"bionic|Target libc/libm/libdl/libdl_android and bionic_libc_platform_headers (TLS)"
	"libcore|libcore-aconfig-flags-native-lib and core runtime headers"
	"libnativehelper|jni_headers, jni_platform_headers, libnativehelper_header_only"
	"dalvik|Shared DEX/vm utility headers"

	# System and framework native support libraries
	"system/libbase|libbase logging, string, file, and macro utilities"
	"system/logging|liblog target and host logging library"
	"system/core|libutils, libcutils, libprocessgroup, system headers"
	"system/libziparchive|libziparchive for reading JAR/APK/ZIP files in dex2oat and libart"
	"system/unwinding|libunwindstack for stack unwinding in libart and libsigchain"
	"system/libprocinfo|libprocinfo dependency of libunwindstack"
	"system/memory/libmeminfo|libmeminfo memory map helpers"
	"system/apex|APEX manifest proto and headers for libart/libnativeloader"
	"system/sepolicy|SELinux file_contexts required by apex rules during Soong analysis"
	"system/linkerconfig|Linker namespace headers for libnativeloader"
	"system/incremental_delivery|incfs headers required by libziparchive"
	"system/tools/aidl|Soong aidl_interface plugin required to parse Android.bp files"
	"system/tools/hidl|Soong hidl_interface plugin required to parse Android.bp files"
	"system/tools/xsdc|Soong xsd_config plugin required to parse Android.bp files"
	"system/tools/sysprop|Soong sysprop_library plugin required to parse Android.bp files"
	"system/libsysprop|libPlatformProperties required by libnativeloader"
	"system/librustutils|Rust/C++ FFI defaults (rust_static_std) required by libunwindstack"
	"test/app_compat/csuite|Soong csuite_test plugin referenced by art/test/Android.bp"
	"frameworks/libs/modules-utils|libmodules-utils-build required by libartbase and libart"
	"frameworks/proto_logging|stats-log-api-gen and atoms.proto for libstatslog_art"

	# External C/C++/Go/Rust libraries
	"external/vixl|libvixl ARM/ARM64 assembler and disassembler for dex2oat codegen"
	"external/zlib|libz for adler32 checksums and ZIP/JAR decompression"
	"external/lz4|liblz4 for boot.art and app image compression"
	"external/lzma|liblzma for XZ minidebuginfo in libelffile and libunwindstack"
	"external/zstd|libzstd compression support for libziparchive/Soong"
	"external/tinyxml2|libtinyxml2 static dependency of libartbase"
	"external/dlmalloc|dlmalloc headers exported by libart_headers"
	"external/boringssl|libcrypto_static for SHA-1 build ID and checksums in dex2oat"
	"external/libcap|libcap capability helpers used by libartbase"
	"external/fmtlib|libfmt formatting dependency of libbase and ART_FORMAT"
	"external/cpu_features|CPU feature probing for target runtime and bionic"
	"external/perfetto|heapprofd_client_api headers/stubs for target libart"
	"external/protobuf|protobuf runtime and aprotoc for aconfig, statslog, apex"
	"external/abseil-cpp|C++ dependency of protobuf and libbase"
	"external/libcxx|libc++ and libc++_static STL for host dex2oat and target libart"
	"external/libcxxabi|libc++abi C++ runtime support"
	"external/compiler-rt|libclang_rt.builtins compiler runtime"
	"external/musl|Host musl libc for static host dex2oat (USE_HOST_MUSL=true)"
	"external/scudo|Scudo allocator required for bionic target libc"
	"external/gwp_asan|GWP-ASan headers required by bionic"
	"external/llvm-libc|LLVM libc functions that bionic's libc.so contains"
	"external/google-highway|SIMD headers for the string functions of bionic's libc.so"
	"external/arm-optimized-routines|ARM64 string/math routines for bionic"
	"external/jemalloc_new|Fallback allocator headers referenced by bionic"
	"external/icu|ICU headers and host libraries referenced by ART/libcore"
	"external/selinux|libselinux dependency of system/core and libnativeloader"
	"external/pcre|libpcre2 dependency of libselinux"
	"external/expat|libexpat XML parser for libnativeloader and system/apex"
	"external/elfutils|libelf headers/library for libelffile and ART tools"
	"external/golang-protobuf|Go protobuf runtime required to build Soong"
	"external/starlark-go|Starlark interpreter required to build Soong"
	"external/go-cmp|Go module required by Soong and Blueprint"
	"external/pogreb|Key-value store required by soong_ui"
	"external/error_prone|Error Prone Soong config referenced by art/tools/ahat"
	"external/googletest|GoogleTest headers referenced during Android.bp parsing"
	"external/rust/android-crates-io|Rust crates required by aconfig storage API"
	"external/rust/cxx|cxx-bridge-header required by libaconfig_storage_read_api_cc"
	"external/sqlite|libsqlite required by embedded host python tools (generate_operator_out, ndkstubgen)"
	"packages/modules/StatsD|StatsD headers and statslog codegen support"
	"packages/modules/common|Mainline module Soong build definitions"
	"toolchain/pgo-profiles|PGO profile inputs referenced by art and bionic Android.bp"
)

if [[ "${LIST_ONLY}" == "1" ]]; then
	printf '%-58s %s\n' "PATH" "PURPOSE"
	printf '%-58s %s\n' "----" "-------"
	for entry in "${REPOS[@]}"; do
		printf '%-58s %s\n' "${entry%%|*}" "${entry#*|}"
	done
	echo "Total repositories: ${#REPOS[@]}"
	exit 0
fi

if [[ ! -f "${MANIFEST}" ]]; then
	echo "ERROR: manifest not found: ${MANIFEST}" >&2
	exit 1
fi

if ! command -v python3 >/dev/null 2>&1; then
	echo "ERROR: python3 is required to parse ${MANIFEST}" >&2
	exit 1
fi

# Extract <path> <url> <revision> tuples and <linkfile>/<copyfile> directives from build-manifest.xml.
REPO_PATHS_FILE="$(mktemp)"
PLAN_FILE="$(mktemp)"
LINKS_FILE="$(mktemp)"
trap 'rm -f "${REPO_PATHS_FILE}" "${PLAN_FILE}" "${LINKS_FILE}"' EXIT

for entry in "${REPOS[@]}"; do
	printf '%s\n' "${entry%%|*}" >> "${REPO_PATHS_FILE}"
done

python3 - "${MANIFEST}" "${REPO_PATHS_FILE}" "${PLAN_FILE}" "${LINKS_FILE}" <<'PY'
import sys
import xml.etree.ElementTree as ET

manifest_path, paths_file, plan_path, links_path = sys.argv[1:5]
tree = ET.parse(manifest_path)
root = tree.getroot()

remotes = {}
for r in root.findall("remote"):
    name = r.attrib["name"]
    fetch = r.attrib["fetch"]
    if fetch == "..":
        fetch = "https://github.com"
    remotes[name] = (fetch.rstrip("/"), r.attrib.get("revision", ""))

default_elem = root.find("default")
default_remote = default_elem.attrib.get("remote", "github")
default_rev = default_elem.attrib.get("revision", "")

projects = {}
for p in root.findall("project"):
    path = p.attrib.get("path", p.attrib["name"])
    projects[path] = p

missing = []
wanted = [line.strip() for line in open(paths_file, encoding="utf-8") if line.strip()]
with open(plan_path, "w", encoding="utf-8") as pf, open(links_path, "w", encoding="utf-8") as lf:
    for path in wanted:
        if path not in projects:
            missing.append(path)
            continue
        elem = projects[path]
        attr = elem.attrib
        rname = attr.get("remote", default_remote)
        fetch_base, remote_rev = remotes[rname]
        rev = attr.get("revision", remote_rev or default_rev)
        url = f"{fetch_base}/{attr['name']}.git"
        pf.write(f"{path}\t{url}\t{rev}\n")
        for link in elem.findall("linkfile"):
            lf.write(f"link\t{path}\t{link.attrib['src']}\t{link.attrib['dest']}\n")
        for copy in elem.findall("copyfile"):
            lf.write(f"copy\t{path}\t{copy.attrib['src']}\t{copy.attrib['dest']}\n")

if missing:
    for m in missing:
        print(f"MISSING_IN_MANIFEST: {m}", file=sys.stderr)
    sys.exit(1)
PY

TOTAL="$(wc -l < "${PLAN_FILE}")"
echo "Manifest: ${MANIFEST}"
echo "Target:   ${DEST_DIR}"
echo "Repos:    ${TOTAL} (shallow depth=1, pinned SHA-1 revisions)"
echo "Patches:  ${PATCH_DIR}"

fetch_one() {
	local path="$1"
	local url="$2"
	local rev="$3"
	local target="${DEST_DIR}/${path}"

	if [[ "${DRY_RUN}" == "1" ]]; then
		printf '[dry-run] mkdir -p "%s" && git -C "%s" init -q && git -C "%s" fetch --depth=1 "%s" "%s" && git -C "%s" checkout -q --detach FETCH_HEAD\n' \
			"${target}" "${target}" "${target}" "${url}" "${rev}" "${target}"
		return 0
	fi

	mkdir -p "${target}"
	if [[ -d "${target}/.git" ]]; then
		local cur_rev=""
		cur_rev="$(git -C "${target}" rev-parse --verify HEAD 2>/dev/null || true)"
		if [[ "${cur_rev}" == "${rev}" ]]; then
			echo "[skip]  ${path} (${rev:0:12})"
			return 0
		fi
	else
		git -C "${target}" init -q
	fi

	echo "[fetch] ${path} (${rev:0:12})"
	local attempt
	for attempt in 1 2 3; do
		if git -C "${target}" fetch --depth=1 --no-tags -q "${url}" "${rev}"; then
			git -C "${target}" checkout -q --detach FETCH_HEAD
			echo "[done]  ${path}"
			return 0
		fi
		echo "[retry] ${path} (attempt ${attempt}/3 failed)" >&2
		sleep $((attempt * 3))
	done
	echo "ERROR: failed to fetch ${path} from ${url} @ ${rev}" >&2
	return 1
}

export DEST_DIR DRY_RUN
export -f fetch_one

if [[ "${DRY_RUN}" == "1" ]]; then
	while IFS=$'\t' read -r path url rev; do
		fetch_one "${path}" "${url}" "${rev}"
	done < "${PLAN_FILE}"
	while IFS=$'\t' read -r kind proj src dst; do
		echo "[dry-run] ${kind} ${proj}/${src} -> ${dst}"
	done < "${LINKS_FILE}"
	echo "[dry-run] Apply patches from ${PATCH_DIR}/*.patch to ${DEST_DIR}/art:"
	if [[ -d "${PATCH_DIR}" ]]; then
		for p in "${PATCH_DIR}"/*.patch; do
			[[ -f "${p}" ]] || continue
			echo "[dry-run] git -C \"${DEST_DIR}/art\" apply \"${p}\""
		done
	fi
	echo "[dry-run] OK: all ${TOTAL} manifest entries verified."
	exit 0
fi

# Verify free space on the target filesystem (at least 60 GiB must remain free).
mkdir -p "$(dirname "${DEST_DIR}")"
TARGET_AVAIL_KB="$(LC_ALL=C df -Pk "$(dirname "${DEST_DIR}")" | awk 'NR==2 {print $4}')"
if [[ -n "${TARGET_AVAIL_KB}" ]] && (( TARGET_AVAIL_KB < 62914560 )); then
	echo "ERROR: less than 60 GiB free on target filesystem ($((TARGET_AVAIL_KB / 1048576)) GiB available)." >&2
	exit 1
fi

mkdir -p "${DEST_DIR}"
xargs -P "${JOBS}" -n 3 bash -c 'fetch_one "$1" "$2" "$3"' _ < "${PLAN_FILE}"

# Process <linkfile> and <copyfile> directives from build-manifest.xml.
while IFS=$'\t' read -r kind proj src dst; do
	[[ -n "${kind}" ]] || continue
	dst_path="${DEST_DIR}/${dst}"
	src_path="${DEST_DIR}/${proj}/${src}"
	mkdir -p "$(dirname "${dst_path}")"
	if [[ "${kind}" == "link" ]]; then
		rel_src="$(python3 -c 'import os,sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' "${src_path}" "$(dirname "${dst_path}")")"
		ln -sfn "${rel_src}" "${dst_path}"
	elif [[ "${kind}" == "copy" ]]; then
		cp -af "${src_path}" "${dst_path}"
	fi
done < "${LINKS_FILE}"

# apply_patches <directory with patches> <repository>
apply_patches() {
	local dir="$1" repo="$2" stamp want cur="" p
	[[ -d "${dir}" ]] || return 0
	stamp="${repo}/.nx2p-patches.sha256"
	want="$(cat "${dir}"/*.patch 2>/dev/null | sha256sum | awk '{print $1}')"   # what they say, not where they lie
	[[ -f "${stamp}" ]] && cur="$(cat "${stamp}")"
	if [[ -n "${want}" && "${cur}" == "${want}" ]]; then
		echo "Patches already applied to ${repo} (stamp ${want:0:12})."
		return 0
	fi
	git -C "${repo}" checkout -q -- .
	for p in "${dir}"/*.patch; do
		[[ -f "${p}" ]] || continue
		echo "Applying $(basename "${p}") to ${repo} ..."
		git -C "${repo}" apply --check "${p}"
		git -C "${repo}" apply "${p}"
	done
	printf '%s\n' "${want}" > "${stamp}"
}
apply_patches "${PATCH_DIR}" "${DEST_DIR}/art"
apply_patches "$(dirname "${PATCH_DIR}")/scudo" "${DEST_DIR}/external/scudo"
apply_patches "$(dirname "${PATCH_DIR}")/bionic" "${DEST_DIR}/bionic"

echo "Done: minimal ART tree prepared in ${DEST_DIR}."
du -sh "${DEST_DIR}"
df -h "$(dirname "${DEST_DIR}")"
