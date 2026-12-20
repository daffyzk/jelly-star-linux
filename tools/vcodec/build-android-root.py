#!/usr/bin/env python3
# assemble a minimal 32-bit android root for the stock vpud video daemon from the phone's own
# stock images (vendor_a, system_a, runtime + vndk apex payloads). output is private: it holds
# unihertz/mediatek/google binaries and must never be committed or published.
import os, subprocess, sys

ex = sys.argv[1]            # extracted/
out = sys.argv[2]           # output root
imgs = {
    'vendor': f'{ex}/vendor-img/vendor_a.img',
    'system': f'{ex}/super/system_a.img',
    'runtime': f'{ex}/apex/com.android.runtime.img',
    'vndk': f'{ex}/apex/com.android.vndk.current.img',
}
# (image, dir in image, dir in output) in search order, like the vendor linker namespace
search = [
    ('vendor', '/lib/mt6789', '/vendor/lib/mt6789'),
    ('vendor', '/lib', '/vendor/lib'),
    ('vndk', '/lib', '/vendor/lib/vndk'),
    ('runtime', '/lib/bionic', '/system/lib'),
    ('system', '/system/lib', '/system/lib'),
]
tmp = out + '.tmp'
os.makedirs(tmp, exist_ok=True)

def dump(img, path, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    subprocess.run(['debugfs', '-R', f'dump {path} {dst}', imgs[img]],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return os.path.exists(dst) and os.path.getsize(dst) > 0

def needed(f):
    r = subprocess.run(['llvm-readelf', '-d', f], capture_output=True, text=True).stdout
    return [l.split('[')[1].split(']')[0] for l in r.splitlines() if '(NEEDED)' in l]

def find(lib):
    for img, d, o in search:
        dst = out + o + '/' + lib
        if os.path.exists(dst):
            return dst
        t = f'{tmp}/{img}_{lib}'
        if dump(img, f'{d}/{lib}', t):
            os.makedirs(out + o, exist_ok=True)
            os.replace(t, dst)
            return dst
    return None

roots = []
for b in [a for a in sys.argv[3:] if a.startswith('lib:')]:
    # libraries the daemon dlopens by absolute /vendor/lib path
    p = find(b[4:])
    if p:
        roots.append(p)
    else:
        print('missing dlopen lib', b[4:])
for b in [a for a in sys.argv[3:] if not a.startswith('lib:')]:
    dst = out + '/vendor/bin/' + os.path.basename(b)
    if dump('vendor', b, dst):
        os.chmod(dst, 0o755)
        roots.append(dst)
    else:
        print('missing binary', b)
dump('runtime', '/bin/linker', out + '/system/bin/linker')
os.chmod(out + '/system/bin/linker', 0o755)

seen, todo, missing = set(), list(roots), []
while todo:
    f = todo.pop()
    for lib in needed(f):
        if lib in seen:
            continue
        seen.add(lib)
        p = find(lib)
        if p:
            todo.append(p)
        else:
            missing.append(lib)
for root, _, files in os.walk(out):
    for n in sorted(files):
        print(os.path.relpath(os.path.join(root, n), out))
print('missing:', missing)
