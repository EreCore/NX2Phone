#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes /vendor/etc/selinux for our own vendor part.

init loads /vendor/etc/selinux/precompiled_sepolicy if its three .sha256 files say the same as
those of /system, /system_ext and /product (system/core/init/selinux.cpp,
FindPrecompiledSplitPolicy). Otherwise it would call secilc on the console, which costs
seconds. So the policy is compiled here, with the package's own secilc, from the package's
policy and the few types of our services (services.tsv).

Project maintainer: EreCore (Dean Schroeder)
  build.py <out dir> [--package <dir>]"""
import argparse
import os
import re
import shutil
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--package', default=os.environ.get('NX2P_PACKAGE', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../external/package')))
ap.add_argument('--version', default='202604', help='vendor policy version, has to have a mapping file')
o = ap.parse_args()
if not os.path.exists(o.package + '/system/etc/selinux/plat_sepolicy.cil'):
    print('SKIP: no unpacked package in', o.package)
    sys.exit(77)
os.makedirs(o.out, exist_ok=True)

services = []
for line in open(here + '/services.tsv', encoding='utf-8'):
    if line.strip() and not line.startswith('#'):
        stype, hal, prog = line.rstrip('\n').split('\t')
        services.append((stype, hal, prog))

# system/sepolicy/public/te_macros: hal_server_domain, init_daemon_domain, tmpfs_domain
cil = ['; SPDX-License-Identifier: GPL-2.0-or-later',
       '; Our services. Made by os/init/policy/build.py from services.tsv.',
       '; Project maintainer: EreCore (Dean Schroeder)']
for t, hal, _ in services:
    cil += [f'(type {t})', f'(roletype object_r {t})',
            f'(typeattributeset domain ({t}))', f'(typeattributeset halserverdomain ({t}))',
            f'(typeattributeset {hal}_server ({t}))', f'(typeattributeset {hal} ({t}))',
            f'(type {t}_exec)', f'(roletype object_r {t}_exec)',
            f'(typeattributeset exec_type ({t}_exec))', f'(typeattributeset vendor_file_type ({t}_exec))',
            f'(typeattributeset file_type ({t}_exec))',
            f'(allow init {t}_exec (file (read getattr map execute open)))',
            f'(allow init {t} (process (transition siginh rlimitinh)))',
            f'(allow {t} {t}_exec (file (read getattr map execute open entrypoint)))',
            f'(typetransition init {t}_exec process {t})',
            f'(type {t}_tmpfs)', f'(roletype object_r {t}_tmpfs)', f'(typeattributeset file_type ({t}_tmpfs))',
            f'(typetransition {t} tmpfs file {t}_tmpfs)',
            f'(allow {t} {t}_tmpfs (file (read write getattr map)))',
            f'(allow {t} gpu_device (chr_file (ioctl read write getattr lock append map open)))']
with open(o.out + '/vendor_sepolicy.cil', 'w', encoding='utf-8') as f:
    f.write('\n'.join(cil) + '\n')

with open(o.out + '/vendor_file_contexts', 'w', encoding='utf-8') as f:
    f.write('# SPDX-License-Identifier: GPL-2.0-or-later\n# Made by os/init/policy/build.py from services.tsv.\n'
            '# Project maintainer: EreCore (Dean Schroeder)\n')
    f.write('/dev/nx2gfx\tu:object_r:gpu_device:s0\n')
    for t, _, prog in services:
        f.write(re.sub(r'([.+*?^$(){}|\[\]])', r'\\\1', prog).replace('/vendor/', '/(vendor|system/vendor)/', 1) + f'\tu:object_r:{t}_exec:s0\n')
# without these files the readers fall back to nothing at all, and say so on every start
for name in ('vendor_property_contexts', 'vendor_service_contexts', 'vendor_hwservice_contexts', 'vendor_seapp_contexts',
             'vndservice_contexts'):
    with open(f'{o.out}/{name}', 'w', encoding='utf-8') as f:
        f.write('# SPDX-License-Identifier: GPL-2.0-or-later\n# Nothing of our own yet. Project maintainer: EreCore (Dean Schroeder)\n')
with open(o.out + '/plat_sepolicy_vers.txt', 'w', encoding='ascii') as f:
    f.write(o.version + '\n')

files = ['/system/etc/selinux/plat_sepolicy.cil']
flags = ['-m', '-M', 'true', '-G', '-N', '-c', '30']   # as init's OpenSplitPolicy
for part, name in (('system', 'plat'), ('system_ext', 'system_ext'), ('product', 'product')):
    base = f'/{part}/etc/selinux'
    if name != 'plat' and os.path.exists(f'{o.package}{base}/{name}_sepolicy.cil'):
        files.append(f'{base}/{name}_sepolicy.cil')
    for m in (f'{base}/mapping/{o.version}.cil', f'{base}/mapping/{o.version}.compat.cil'):
        if os.path.exists(o.package + m):
            files.append(m)
    sha = f'{o.package}{base}/{name}_sepolicy_and_mapping.sha256'
    if os.path.exists(sha):   # init compares the first lines
        shutil.copyfile(sha, f'{o.out}/precompiled_sepolicy.{name}_sepolicy_and_mapping.sha256')
genfs = f'/system/etc/selinux/plat_sepolicy_genfs_{o.version}.cil'
if os.path.exists(o.package + genfs):
    files.append(genfs)
r = subprocess.run([here + '/../package_program.sh', '-a', o.out, '/system/bin/secilc', *flags, *files, '/out/vendor_sepolicy.cil',
                    '-o', '/out/precompiled_sepolicy', '-f', '/dev/null'], env={**os.environ, 'NX2P_PACKAGE': os.path.abspath(o.package)},
                   capture_output=True, text=True)
said = '\n'.join(x for x in (r.stdout + r.stderr).splitlines() if 'generated linker configuration' not in x)
if r.returncode:
    print(said)
    sys.exit(f'secilc: status {r.returncode}')
print(f'{o.out}/precompiled_sepolicy: {os.path.getsize(o.out + "/precompiled_sepolicy")} bytes, {len(services)} services of our own')
