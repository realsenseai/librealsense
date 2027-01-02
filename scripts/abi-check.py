# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
"""Compare the public API/ABI of librealsense between two git refs.

    python scripts/abi-check.py                         # previous release vs HEAD
    python scripts/abi-check.py HEAD^1 HEAD             # PR merge commit vs its base (CI)
    python scripts/abi-check.py v2.59.2 origin/r/2.59.3

The previous release is the highest v2.X.Y tag whose major.minor is not above the one in
include/librealsense2/rs.h. Reports:
  ABI BREAK  - removed / changed C functions or exports, existing enum values that moved,
               changed or removed public structs and callback interfaces
  SOURCE     - enum names renamed (same value) or removed, headers removed
  ADDED      - new functions, exports, enum values, structs (no action)
Fails when ABI BREAK or SOURCE items exist and the minor version was not bumped since the previous release.
"""
import os
import re
import subprocess
import sys


def git(*args):
    return subprocess.run(['git', *args], capture_output=True, text=True, encoding='utf-8').stdout


def version(ref):
    rs_h = git('show', f'{ref}:include/librealsense2/rs.h')
    return tuple(int(re.search(rf'#define\s+RS2_API_{p}_VERSION\s+(\d+)', rs_h).group(1)) for p in ('MAJOR', 'MINOR', 'PATCH'))


def previous_release(ver):
    tags = [(tuple(map(int, m.groups())), t) for t in git('tag', '-l', 'v*').split()
            for m in [re.fullmatch(r'v(\d+)\.(\d+)\.(\d+)', t)] if m]
    return max(t for t in tags if t[0][:2] <= ver[:2])


def headers(ref):
    for f in git('ls-tree', '-r', '--name-only', ref, 'include/librealsense2/').split():
        if f.endswith(('.h', '.hpp')):
            t = git('show', f'{ref}:{f}')
            t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
            yield f, re.sub(r'//[^\n]*|^\s*#(?:[^\n]*\\\n)*[^\n]*', '', t, flags=re.M)


def scan(ref):
    enums, funcs, structs, files = {}, {}, {}, set()
    for f, t in headers(ref):
        files.add(f)
        for m in re.finditer(r'typedef\s+enum\s+(\w+)\s*\{(.*?)\}', t, re.S):
            v, vals = -1, {}
            for item in filter(None, (i.strip() for i in m.group(2).split(','))):
                n, _, e = item.partition('=')
                e = e.strip()
                if e:
                    try:
                        v = int(e, 0)
                    except ValueError:
                        v = e
                else:
                    v = v + 1 if isinstance(v, int) else f'{v}+1'
                vals[n.strip()] = v
            enums[m.group(1)] = vals
        if f.endswith('.h'):
            for m in re.finditer(r'([\w\s\*]+?)\b(rs2_\w+)\s*\(([^;{]*?)\)\s*;', t):
                funcs[m.group(2)] = ' '.join((m.group(1) + '(' + m.group(3) + ')').split())
        for m in re.finditer(r'(?:typedef\s+)?struct\s+(\w+)\s*(?::[^{]*)?\{(.*?)\}\s*\w*\s*;', t, re.S):
            structs[m.group(1)] = ' '.join(m.group(2).split())
    exports = {l.strip() for l in git('show', f'{ref}:src/realsense.def').splitlines() if l.strip().startswith('rs2_')}
    return enums, funcs, structs, files, exports


def main(old, new):
    nv = version(new)
    rv, release = previous_release(nv)
    if nv[:2] != rv[:2]:
        print(f'{new} ({".".join(map(str, nv))}) already bumped the minor version since {release}: API/ABI breaks are allowed')
        return 0
    old_enums, old_funcs, old_structs, old_files, old_exports = scan(old)
    new_enums, new_funcs, new_structs, new_files, new_exports = scan(new)
    abi, src, add = [], [], []
    for n in old_funcs:
        if n not in new_funcs:
            abi.append(f'function removed: {n}')
        elif old_funcs[n] != new_funcs[n]:
            abi.append(f'signature changed: {n}\n      {old_funcs[n]}\n   -> {new_funcs[n]}')
    add += [f'function: {n}' for n in new_funcs if n not in old_funcs]
    abi += [f'export removed: {n}' for n in sorted(old_exports - new_exports)]
    for k in sorted(set(old_enums) | set(new_enums)):
        a, b = old_enums.get(k, {}), new_enums.get(k, {})
        for n, v in a.items():
            if n.endswith('_COUNT'):
                continue
            if n in b and b[n] != v:
                abi.append(f'enum value moved: {k}.{n} {v} -> {b[n]}')
            elif n not in b:
                to = [m for m, w in b.items() if w == v and m not in a]
                src.append(f'enum {k}.{n} ' + (f'renamed to {to[0]} (same value)' if to else 'removed'))
        add += [f'enum {k}.{n}' for n in b if n not in a and not n.endswith('_COUNT')]
    for n in sorted(set(old_structs) | set(new_structs)):
        if n in old_structs and n not in new_structs:
            abi.append(f'struct removed: {n}')
        elif n in old_structs and old_structs[n] != new_structs[n]:
            abi.append(f'struct changed: {n}')
        elif n not in old_structs:
            add.append(f'struct {n}')
    src += [f'header removed: {f}' for f in sorted(old_files - new_files)]

    lines = [f'API/ABI of {new} ({".".join(map(str, nv))}) vs {old}, previous release {release}']
    for title, items in (('ABI BREAK', abi), ('SOURCE', src), ('ADDED', add)):
        lines += [f'== {title} ({len(items)})'] + ['   ' + i for i in items]
    failed = bool(abi or src)
    if failed:
        lines.append(f'\nPublic API/ABI breaks need a minor version bump and never go into a patch release: '
                     f'bump RS2_API_MINOR_VERSION to {nv[0]}.{nv[1] + 1}.0 in include/librealsense2/rs.h and package.xml'
                     f' (or, for an API of an unreleased camera, have a maintainer add the api-break-approved label)')
    report = '\n'.join(lines)
    print(report)
    if os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(os.environ['GITHUB_STEP_SUMMARY'], 'a') as f:
            f.write(f'```\n{report}\n```\n')
    return 1 if failed else 0


if __name__ == '__main__':
    if len(sys.argv) > 3:
        sys.exit(__doc__)
    new = sys.argv[2] if len(sys.argv) == 3 else 'HEAD'
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else previous_release(version(new))[1], new))
