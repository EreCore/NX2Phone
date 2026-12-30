#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Mesa for ARM64 from Debian, so that the simulator can draw real pictures.
# Project maintainer: EreCore (Dean Schroeder)
#
#   python3 -I fetch.py                    the default: llvmpipe from Debian 13
#   python3 -I fetch.py console            Mesa 26.2.2 with Zink and Lavapipe: the same way
#                                          as on the console (there Zink on NVK, 26.2.2)
#
# Resolves the dependencies from the package index itself, checks each
# file against its SHA-256 and unpacks only libraries and drivers. Nothing
# is installed and no script of a package is started; the libraries are
# only used in QEMU.
import hashlib, io, json, lzma, os, re, subprocess, sys, tarfile, time, urllib.request

CONSOLE = sys.argv[1:] == ['console']
if sys.argv[1:] and not CONSOLE:
    sys.exit('fetch.py [console]')
# The snapshot is from a day on which Debian had exactly the console's version.
MIRROR = 'https://snapshot.debian.org/archive/debian/20260912T000000Z/' if CONSOLE else 'https://deb.debian.org/debian/'
SUITE = 'sid' if CONSOLE else 'trixie'
ROOTS = ['libegl1', 'libgles2', 'libegl-mesa0', 'libgl1-mesa-dri', 'libstdc++6'] + (['mesa-vulkan-drivers', 'libvulkan1'] if CONSOLE else [])
# The C library comes from the toolchain: loader and libc have to belong together.
WITHOUT = re.compile(r'^(libc6|libgcc-s1|debconf|dpkg|tar|perl.*|init-.*|systemd.*|adduser|.*-common|.*-data|gcc-\d+-base)$')

def get(url):
    a = urllib.request.Request(url, headers={'User-Agent': 'fetch'})
    for attempt in range(5):
        try:
            with urllib.request.urlopen(a, timeout=120) as r:
                return r.read()
        except OSError as e:   # the archive of snapshots likes to slow down
            if attempt == 4:
                raise
            print(f'   {url.rsplit("/", 1)[-1]}: {e}, once more')
            time.sleep(5 * (attempt + 1))

def directory():
    text = lzma.decompress(get(f'{MIRROR}dists/{SUITE}/main/binary-arm64/Packages.xz')).decode()
    packages, provides = {}, {}
    for block in text.split('\n\n'):
        f = dict(re.findall(r'^([A-Za-z0-9-]+): (.*)$', block, re.M))
        if 'Package' not in f:
            continue
        packages[f['Package']] = f
        for p in re.split(r',\s*', f.get('Provides', '')):
            if p:
                provides.setdefault(p.split()[0], []).append(f['Package'])
    return packages, provides

def ar(data):
    assert data[:8] == b'!<arch>\n', 'no Debian package'
    i = 8
    while i + 60 <= len(data):
        name = data[i:i + 16].decode().strip().rstrip('/')
        n = int(data[i + 48:i + 58])
        yield name, data[i + 60:i + 60 + n]
        i += 60 + n + (n & 1)

def main():
    dest = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../external/tools/mesa-arm64' + ('-console' if CONSOLE else ''))
    os.makedirs(dest, exist_ok=True)
    packages, provides = directory()
    pending, finished = list(ROOTS), {}
    while pending:
        n = pending.pop()
        if n in finished or WITHOUT.match(n):
            continue
        p = packages.get(n) or (packages.get(provides[n][0]) if n in provides else None)
        if not p:
            sys.exit(f'ERROR: package {n} is not in the index')
        finished[n] = p
        for field in ('Depends', 'Pre-Depends'):
            for part in re.split(r',\s*', p.get(field, '')):
                if part:
                    pending.append(re.split(r'[ (:|]', part.strip())[0])
    listing = {p['Package']: p for p in finished.values()}
    print(f'{len(listing)} packages, {sum(int(p["Size"]) for p in listing.values()) / 1e6:.1f} MB')
    with open(os.path.join(dest, 'origin.txt'), 'w') as h:
        for n in sorted(listing):
            p = listing[n]
            data = get(MIRROR + p['Filename'])
            s = hashlib.sha256(data).hexdigest()
            if s != p['SHA256']:
                sys.exit(f'ERROR: the checksum of {n} is wrong')
            h.write(f'{n} {p["Version"]} {s} {MIRROR}{p["Filename"]}\n')
            for name, part in ar(data):
                if not name.startswith('data.tar'):
                    continue
                if name.endswith('.zst'):
                    part = subprocess.run(['zstd', '-dcq'], input=part, stdout=subprocess.PIPE, check=True).stdout
                with tarfile.open(fileobj=io.BytesIO(part)) as t:
                    for m in t:
                        q = os.path.normpath(m.name)
                        if q.startswith(('/', '..')) or not re.search(r'(^|/)(lib|usr/lib|usr/share/glvnd|usr/share/drirc\.d)(/|$)', q):
                            continue
                        if m.isfile() or m.issym() or m.isdir():
                            t.extract(m, dest, filter='data')
            print('  ', n, p['Version'])
    if CONSOLE:   # Lavapipe with a fixed path, so that the loader takes nothing from the PC
        lvp = os.path.join(dest, 'usr/lib/aarch64-linux-gnu/libvulkan_lvp.so')
        if not os.path.exists(lvp):
            sys.exit('ERROR: Lavapipe is missing in the package')
        with open(os.path.join(dest, 'lavapipe.json'), 'w') as h:
            json.dump({'file_format_version': '1.0.1', 'ICD': {'library_path': lvp, 'api_version': '1.4.354'}}, h)
    print('done:', dest)

main()
