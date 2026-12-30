#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads an init script and all it imports the way init does, and names what init would
reject or not find: words, argument counts, services, programs, users, files, waits.

The rules are not written down here a second time: commands and service options come from
init's own tables (builtins.cpp, service_parser.cpp, capabilities.cpp), users from
android_filesystem_config.h, programs from the unpacked package.

Project maintainer: EreCore (Dean Schroeder)
  rc_check.py <script in the phone system> --package <dir> --sources <dir> --init <os/init>
                [--foreign <path>=<service>[,<service>]] [--list]
Exit: 0 fine, 1 errors, 77 package or sources are not there (nothing checked)."""
import argparse
import os
import re
import sys

ap = argparse.ArgumentParser()
ap.add_argument('rc')
ap.add_argument('--package', required=True)
ap.add_argument('--sources', required=True)
ap.add_argument('--init', required=True)
ap.add_argument('--foreign', action='append', default=[], help='a script of another package that is not here yet')
ap.add_argument('--list', action='store_true', help='print the services in the order of definition')
o = ap.parse_args()
SRC = f'{o.sources}/android_system_core'
if not (os.path.isdir(o.package + '/system/bin') and os.path.isdir(SRC + '/init')):
    print(f'SKIP: no unpacked package in {o.package} or no sources in {o.sources}')
    sys.exit(77)
foreign = dict(x.split('=', 1) for x in o.foreign)

errors, notes = [], []


def text(p):
    with open(p, encoding='utf-8', errors='replace') as f:
        return f.read()


def table(path, name):
    """{"word", {min, max, ...}} entries of a keyword map in init's source"""
    s = text(path)
    s = s[s.index(name):]
    out = {}
    for m in re.finditer(r'\{"([\w.]+)",\s*\{\s*([\w ]+?),\s*([\w +]+?),', s):
        lo, hi = m.group(2), m.group(3)
        hi = 10**6 if 'kMax' in hi else 13 if 'NR_SVC' in hi else int(hi)   # 12 supplementary groups + 1
        out[m.group(1)] = (int(lo), hi)
    return out


builtins = table(SRC + '/init/builtins.cpp', 'Builtin-function-map start')
options = table(SRC + '/init/service_parser.cpp', 'parser_map = {')
caps = set(re.findall(r'CAP_MAP_ENTRY\((\w+)\)', text(SRC + '/init/capabilities.cpp')))
users = {m.group(1).lower() for m in re.finditer(r'#define AID_(\w+)\s+\d+',
         text(SRC + '/libcutils/include/private/android_filesystem_config.h'))}
users |= {u.replace('_', '') for u in users}   # AID_MEDIA_DRM is called mediadrm
if len(builtins) < 40 or len(options) < 35 or len(caps) < 38 or len(users) < 100:
    sys.exit(f'tables not read: {len(builtins)} commands, {len(options)} options, {len(caps)} capabilities, {len(users)} users')


def real(p):
    """a path of the phone system -> the file here, or None"""
    base = os.path.basename(p)
    if p.startswith('/system/etc/init/hw/nx2phone') and os.path.exists(f'{o.init}/{base}'):
        return f'{o.init}/{base}'
    if p.startswith('/vendor/'):
        q = f'{o.init}/vendor/{p[8:]}'
        return q if os.path.exists(q) else None
    for top in ('/system/', '/system_ext/', '/product/', '/apex/'):
        if p.startswith(top):
            q = o.package + p
            for _ in range(8):   # links of the package are absolute
                if not os.path.islink(q):
                    break
                t = os.readlink(q)
                q = o.package + t if t.startswith('/') else os.path.join(os.path.dirname(q), t)
            return q if os.path.exists(q) else None
    q = f'{o.package}/root{p}'
    return q if os.path.exists(q) else None


def lines(s):
    """init's tokenizer: words of each logical line with its number"""
    n, i, start, words, w, have = 1, 0, 1, [], '', False
    while i <= len(s):
        c = s[i] if i < len(s) else '\n'
        if c == '\\' and i + 1 < len(s):
            d = s[i + 1]
            if d == '\n':
                n += 1
                i += 2
                while i < len(s) and s[i] in ' \t':
                    i += 1
                continue
            w += {'n': '\n', 'r': '\r', 't': '\t'}.get(d, d)
            have = True
            i += 2
            continue
        if c == '"':
            e = s.find('"', i + 1)
            if e < 0:
                errors.append(f'line {n}: quotation mark is not closed')
                return
            w += s[i + 1:e]
            n += s.count('\n', i, e)
            have = True
            i = e + 1
            continue
        if c == '#' and not have:
            while i < len(s) and s[i] != '\n':
                i += 1
            continue
        if c in ' \t\r\n':
            if have:
                words.append(w)
                w, have = '', False
            if c == '\n':
                if words:
                    yield start, words
                n += 1
                start, words = n, []
            i += 1
            continue
        if not words and not have:
            start = n
        w += c
        have = True
        i += 1


services, actions, used, triggers, waits, seen = {}, [], [], {'early-init', 'init', 'late-init', 'charger'}, [], []


def user_ok(u):
    return u.isdigit() or u.lower() in users


def option(at, name, w):
    if w[0] not in options:
        errors.append(f'{at}: unknown option "{w[0]}" in service {name}')
        return
    lo, hi = options[w[0]]
    if not lo <= len(w) - 1 <= hi:
        errors.append(f'{at}: {w[0]} has {len(w) - 1} arguments, allowed {lo} to {hi}')
    if w[0] == 'capabilities':
        errors.extend(f'{at}: unknown capability {c}' for c in w[1:] if c not in caps)
    if w[0] in ('user', 'group'):
        errors.extend(f'{at}: unknown user {u}' for u in w[1:] if not user_ok(u))
    if w[0] == 'onrestart':
        command(at, w[1:], weak=True)


def command(at, w, weak=False):
    if w[0] not in builtins:
        errors.append(f'{at}: unknown command "{w[0]}"')
        return
    lo, hi = builtins[w[0]]
    if not lo <= len(w) - 1 <= hi:
        errors.append(f'{at}: {w[0]} has {len(w) - 1} arguments, allowed {lo} to {hi}')
    if w[0] in ('start', 'stop', 'restart', 'exec_start', 'enable'):
        used.append((at, w[0], w[-1], weak))
    if w[0] == 'trigger':
        triggers.add(w[1])
    if w[0] == 'wait_for_prop':
        waits.append((at, w[1], w[2]))
    if w[0] in ('chown',):
        errors.extend(f'{at}: unknown user {u}' for u in w[1:-1] if not user_ok(u))
    if w[0] == 'mkdir':
        errors.extend(f'{at}: unknown user {u}' for u in w[3:5] if '=' not in u and not user_ok(u))
    if w[0] in ('exec', 'exec_background') and '--' in w:
        program(at, w[w.index('--') + 1])


def program(at, p):
    if '${' in p:
        notes.append(f'{at}: the program is in a property: {p}')
    elif p.startswith('/vendor/') or p.startswith('/odm/'):
        notes.append(f'{at}: needs a program of our own: {p}')
    elif real(p.replace('/bin/', '/system/bin/', 1) if p.startswith('/bin/') else p) is None:
        errors.append(f'{at}: {p} is not in the package')


def read(path):
    if path in seen:
        return
    seen.append(path)
    if path in foreign:
        for s in foreign[path].split(','):
            services[s] = (path, 0, ['service', s, '(foreign package)'], [])
        notes.append(f'{path}: comes from another part of the work, services {foreign[path]}')
        return
    q = real(path)
    if q is None:
        errors.append(f'{path}: does not exist')
        return
    imports, section = [], None
    for n, w in lines(text(q)):
        at = f'{path}:{n}'
        if w[0] == 'import':
            section = None
            if '${' in w[1]:
                notes.append(f'{at}: the import depends on a property: {w[1]}')
            else:
                imports.append(w[1])
        elif w[0] == 'on':
            section = ('on', at, w[1:])
            actions.append(section + ([],))
            for t in w[1:]:
                if t != '&&' and not t.startswith('property:') and not re.fullmatch(r'[\w-]+', t):
                    errors.append(f'{at}: trigger "{t}" has forbidden characters')
        elif w[0] == 'service':
            if len(w) < 3:
                errors.append(f'{at}: service without a program')
                continue
            if not re.fullmatch(r'[\w.\-@]+', w[1]):
                errors.append(f'{at}: service name "{w[1]}" is not valid')
            fresh = w[1] not in services
            section = ('service', at, w)
            if fresh:
                services[w[1]] = (path, n, w, [])
                program(at, w[2])
            else:
                notes.append(f'{at}: {w[1]} is defined in {services[w[1]][0]}:{services[w[1]][1]} already, init reports that and keeps the first')
                section = ('duplicate', at, w)
        elif section is None:
            errors.append(f'{at}: "{w[0]}" is in no section')
        elif section[0] == 'on':
            actions[-1][3].append(w)
            command(at, w)
        else:
            option(at, section[2][1], w)
            if section[0] == 'service':
                services[section[2][1]][3].append(w)
    for i in imports:   # init reads them after the file itself
        read(i)


read(o.rc)
for at, how, s, weak in used:
    if s not in services and '${' not in s:
        (notes if weak else errors).append(f'{at}: {how} {s}: there is no such service')
for kind, at, t, _ in actions:
    ev = [x for x in t if x != '&&' and not x.startswith('property:')]
    if ev and ev[0] not in triggers:
        notes.append(f'{at}: trigger {ev[0]} comes from no file that is read')
if o.list:
    for s, (p, n, w, opt) in services.items():
        cl = next((x[1:] for x in opt if x[0] == 'class'), ['default'])
        fl = [x[0] for x in opt if x[0] in ('disabled', 'oneshot', 'critical')]
        print(f'{s}\t{" ".join(cl)}\t{" ".join(fl)}\t{" ".join(w[2:])}\t{p}:{n}')
for at, p, v in waits:
    print(f'WAITS {at}: {p} = {v}')
for x in notes:
    print('NOTE', x)
for x in errors:
    print('ERROR', x)
print(f'{o.rc}: {len(seen)} files, {len(services)} services, {len(actions)} actions, {len(waits)} waits, {len(errors)} errors')
sys.exit(1 if errors else 0)
