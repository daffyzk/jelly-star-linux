#!/usr/bin/env python3
# assemble a minimal 64-bit android root for the stock mediatek gnss daemon (mnld) and gps hal
# module (gps.default.so) from the phone's own stock images. runs on the phone: needs debugfs
# and python only.
#   build-gnss-root.py <dir with vendor_a.img and system_a.img> <output root>
# vendor_a/system_a come out of the super partition with tools/lpextract.py. the output holds
# unihertz, mediatek and google binaries: never commit or publish it.
import os, struct, subprocess, sys, tempfile, zipfile

src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
work = tempfile.mkdtemp(prefix='.gnssroot.', dir=out)
imgs = {'vendor': f'{src}/vendor_a.img', 'system': f'{src}/system_a.img'}


def dump(img, path, dst, depth=0):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    # follow symlinks inside the image (debugfs dumps a link as nothing)
    st = subprocess.run(['debugfs', '-R', f'stat {path}', imgs[img]],
                        capture_output=True, text=True).stdout
    for l in st.splitlines():
        if 'link dest:' in l and depth < 8:
            t = l.split('link dest:', 1)[1].strip().strip('"')
            if not t.startswith('/'):
                t = os.path.normpath(os.path.join(os.path.dirname(path), t))
            elif img == 'vendor' and t.startswith('/vendor/'):
                t = t[len('/vendor'):]
            return dump(img, t, dst, depth + 1)
    subprocess.run(['debugfs', '-R', f'dump {path} {dst}', imgs[img]],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return os.path.exists(dst) and os.path.getsize(dst) > 0


def apex_payload(name):
    # an .apex is a zip holding apex_payload.img, an ext4 image
    a = f'{work}/{name}.apex'
    if not dump('system', f'/system/apex/{name}.apex', a):
        sys.exit('missing apex ' + name)
    p = f'{work}/{name}.img'
    with zipfile.ZipFile(a) as z, open(p, 'wb') as f:
        f.write(z.read('apex_payload.img'))
    os.unlink(a)
    imgs[name] = p


apex_payload('com.android.runtime')
apex_payload('com.android.vndk.current')

# (image, dir in image, dir in output), searched in order like the vendor linker namespace
search = [
    ('vendor', '/lib64', '/vendor/lib64'),
    ('vendor', '/lib64/hw', '/vendor/lib64/hw'),
    ('com.android.vndk.current', '/lib64', '/vendor/lib64/vndk'),
    ('com.android.runtime', '/lib64/bionic', '/system/lib64'),
    ('system', '/system/lib64', '/system/lib64'),
]


def needed(path):
    # DT_NEEDED entries of a 64-bit little-endian elf
    with open(path, 'rb') as f:
        d = f.read()
    if d[:4] != b'\x7fELF' or d[4] != 2:
        return []
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x3a)
    secs = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * shentsize) for i in range(shnum)]
    dyn = next((s for s in secs if s[1] == 6), None)       # SHT_DYNAMIC
    if not dyn:
        return []
    strtab = secs[dyn[6]]                                  # sh_link -> .dynstr
    names = []
    for o in range(dyn[4], dyn[4] + dyn[5], 16):
        tag, val = struct.unpack_from('<qQ', d, o)
        if tag == 0:
            break
        if tag == 1:                                       # DT_NEEDED
            s = strtab[4] + val
            names.append(d[s:d.index(b'\0', s)].decode())
    return names


def find(lib):
    for img, d, o in search:
        dst = out + o + '/' + lib
        if os.path.exists(dst):
            return dst
        t = f'{work}/{img}_{lib}'
        if dump(img, f'{d}/{lib}', t):
            os.makedirs(out + o, exist_ok=True)
            os.replace(t, dst)
            return dst
    return None


roots = []
for b in ['/bin/mnld']:
    dst = out + '/vendor/bin/' + os.path.basename(b)
    if not dump('vendor', b, dst):
        sys.exit('missing ' + b)
    os.chmod(dst, 0o755)
    roots.append(dst)
# the stock gps hal module, loaded by our jelly-gnss
hal = find('gps.default.so')
if not hal:
    sys.exit('missing gps.default.so')
roots.append(hal)
# mnld dlopens these at gps start to read the clock calibration from nvram
# (nvdata /APCFG/APRDEB/GPS); without them it runs with a zero frequency uncertainty
for lib in ['libcustom_nvram.so', 'libnvram.so']:
    p = find(lib)
    if p:
        roots.append(p)
    else:
        print('warning: no ' + lib)
dump('com.android.runtime', '/bin/linker64', out + '/system/bin/linker64')
os.chmod(out + '/system/bin/linker64', 0o755)
# vendor config the daemon reads (gps chip settings)
os.makedirs(f'{out}/vendor/etc', exist_ok=True)
subprocess.run(['debugfs', '-R', f'rdump /etc/gnss {out}/vendor/etc', imgs['vendor']],
               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
# libnvram finds the nvdata partition through android's fstab (fs_mgr, fstab.<ro.boot.hardware>)
dump('vendor', '/etc/fstab.mt6789', f'{out}/vendor/etc/fstab.mt6789')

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
subprocess.run(['rm', '-rf', work])
