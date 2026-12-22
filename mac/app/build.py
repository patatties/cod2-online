"""Builds Call of Duty 2.app (CoD2 Online for Apple silicon) from mac/app, reproducibly.

    python mac/app/build.py [--out build/mac-app] [--game-exe <CoD2MP_s.exe>]

Writes into --out:
  Call of Duty 2.app/              the bundle (for a look on Windows; the Unix modes are only in the zip)
  CoD2Online-mac-app.zip           the bundle with its Unix modes (the launcher 0755), for `ditto -x -k` on a Mac
  twofly-mac.json                  the manifest, as the release asset TwoFly and the app read
  cod2-mac-launcher.sh             the launcher, as the release asset the app updates itself from
The bundle: Contents/Info.plist (from Info.plist.in, version = the manifest's), Contents/PkgInfo,
Contents/MacOS/Call of Duty 2 (launcher.sh), Contents/Resources/twofly.json and, only with --game-exe,
Contents/Resources/AppIcon.icns made from the game's own icon. That icon is Activision's artwork: it is never committed and
never part of a public release; build with --game-exe only for the copy in the shared games folder (with the game).
Same inputs, same bytes: fixed file times (SOURCE_DATE_EPOCH or 2026-01-01), sorted entries, fixed compression.
"""
import argparse
import io
import json
import os
import shutil
import struct
import sys
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
APP = 'Call of Duty 2.app'
EXE = 'Call of Duty 2'


def pe_icon_images(path):
    """The images of the first icon group of a Windows exe: [(width, height, bpp, bytes of a one-image .ico)]."""
    data = open(path, 'rb').read()
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        raise SystemExit('%s: not a Windows program' % path)
    nsec = struct.unpack_from('<H', data, pe + 6)[0]
    optsize = struct.unpack_from('<H', data, pe + 20)[0]
    opt = pe + 24
    ddir = opt + (96 if struct.unpack_from('<H', data, opt)[0] == 0x10B else 112)
    res_rva = struct.unpack_from('<I', data, ddir + 16)[0]
    secs = []
    for i in range(nsec):
        vsize, va, rawsize, rawptr = struct.unpack_from('<IIII', data, opt + optsize + i * 40 + 8)
        secs.append((va, max(vsize, rawsize), rawptr))

    def off(rva):
        for va, size, raw in secs:
            if va <= rva < va + size:
                return raw + rva - va
        raise SystemExit('%s: damaged resources' % path)

    base = off(res_rva)

    def walk(o):
        named, ids = struct.unpack_from('<HH', data, o + 12)
        out = {}
        for i in range(named + ids):
            name, target = struct.unpack_from('<II', data, o + 16 + i * 8)
            if target & 0x80000000:
                out[name] = walk(base + (target & 0x7FFFFFFF))
            else:
                out[name] = struct.unpack_from('<II', data, base + target)
        return out

    def leaf(n):
        while isinstance(n, dict):
            n = n[sorted(n)[0]]
        return n

    tree = walk(base)
    if 14 not in tree or 3 not in tree:
        raise SystemExit('%s: no icon' % path)
    rva, size = leaf(tree[14])
    g = data[off(rva):off(rva) + size]
    count = struct.unpack_from('<H', g, 4)[0]
    images = []
    for i in range(count):
        w, h, colors, _, planes, bpp, nbytes, iid = struct.unpack_from('<BBBBHHIH', g, 6 + i * 14)
        irva, isize = leaf(tree[3][iid])
        blob = data[off(irva):off(irva) + isize]
        ico = struct.pack('<HHH', 0, 1, 1) + struct.pack('<BBBBHHII', w, h, colors, 0, planes, bpp, len(blob), 22) + blob
        images.append((w or 256, h or 256, bpp, ico))
    return images


def make_icns(game_exe):
    """A multi-resolution .icns (16 to 512 px and their @2x, PNG entries) from the game's own icon, drawn as a macOS app
    tile: the icon's square on Apple's grid (824 of 1024 px, centred) with rounded corners."""
    from PIL import Image, ImageChops, ImageDraw
    R = getattr(Image, 'Resampling', Image)
    best = {}
    for w, h, bpp, ico in pe_icon_images(game_exe):
        if w == h and (w not in best or bpp > best[w][0]):
            best[w] = (bpp, Image.open(io.BytesIO(ico)).convert('RGBA'))
    if not best:
        raise SystemExit('%s: no square icon' % game_exe)
    src = best[max(best)][1]

    def tile(size):
        inner = round(size * 824 / 1024)
        k = max(1, -(-inner // src.width))  # whole-pixel upscale first (crisp), then down to the size
        art = src.resize((src.width * k, src.height * k), R.NEAREST) if k > 1 else src
        art = art.resize((inner, inner), R.LANCZOS)
        mask = Image.new('L', (inner * 4, inner * 4), 0)
        ImageDraw.Draw(mask).rounded_rectangle((0, 0, inner * 4 - 1, inner * 4 - 1), radius=round(inner * 4 * 0.2237), fill=255)
        mask = mask.resize((inner, inner), R.LANCZOS)
        art.putalpha(ImageChops.multiply(art.getchannel('A'), mask))
        canvas = Image.new('RGBA', (size, size), (0, 0, 0, 0))
        canvas.alpha_composite(art, ((size - inner) // 2, (size - inner) // 2))
        return canvas

    entries = [(b'icp4', 16), (b'icp5', 32), (b'icp6', 64), (b'ic07', 128), (b'ic08', 256), (b'ic09', 512),
               (b'ic11', 32), (b'ic12', 64), (b'ic13', 256), (b'ic14', 512)]
    pngs = {}
    body = b''
    for kind, size in entries:
        if size not in pngs:
            buf = io.BytesIO()
            tile(size).save(buf, 'PNG', optimize=True)
            pngs[size] = buf.getvalue()
        body += kind + struct.pack('>I', 8 + len(pngs[size])) + pngs[size]
    return b'icns' + struct.pack('>I', 8 + len(body)) + body, sorted(best)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', default=os.path.join(HERE, '..', '..', 'build', 'mac-app'))
    ap.add_argument('--game-exe', help="the game's CoD2MP_s.exe (or CoD2SP_s.exe): its icon becomes AppIcon.icns")
    a = ap.parse_args()

    manifest = open(os.path.join(HERE, 'twofly.json'), 'rb').read().replace(b'\r\n', b'\n')
    m = json.loads(manifest)
    version = m['version']
    launcher = open(os.path.join(HERE, 'launcher.sh'), 'rb').read()
    if b'\r' in launcher:
        raise SystemExit('launcher.sh has CR line ends')
    icns, sizes = (None, [])
    if a.game_exe:
        icns, sizes = make_icns(a.game_exe)
    plist = open(os.path.join(HERE, 'Info.plist.in'), 'rb').read().decode('utf-8').replace('\r\n', '\n')
    plist = plist.replace('@VERSION@', version).replace(
        '@ICON@', '\t<key>CFBundleIconFile</key>\n\t<string>AppIcon</string>\n' if icns else '')

    files = [  # (path in the zip, bytes, mode)
        (APP + '/Contents/Info.plist', plist.encode('utf-8'), 0o644),
        (APP + '/Contents/PkgInfo', b'APPL????', 0o644),
        (APP + '/Contents/MacOS/' + EXE, launcher, 0o755),
        (APP + '/Contents/Resources/twofly.json', manifest, 0o644),
    ]
    if icns:
        files.append((APP + '/Contents/Resources/AppIcon.icns', icns, 0o644))
    dirs = sorted({os.path.dirname(p) for p, _, _ in files} | {APP, APP + '/Contents'})

    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    shutil.rmtree(os.path.join(out, APP), ignore_errors=True)
    for p, b, _ in files:
        os.makedirs(os.path.dirname(os.path.join(out, p)), exist_ok=True)
        open(os.path.join(out, p), 'wb').write(b)

    epoch = int(os.environ.get('SOURCE_DATE_EPOCH', '1767225600'))  # 2026-01-01 00:00:00 UTC
    when = time.gmtime(epoch)[:6]
    zpath = os.path.join(out, 'CoD2Online-mac-app.zip')
    with zipfile.ZipFile(zpath, 'w') as z:
        for d in dirs:
            zi = zipfile.ZipInfo(d + '/', when)
            zi.create_system = 3
            zi.external_attr = (0o40755 << 16) | 0x10
            z.writestr(zi, b'')
        for p, b, mode in sorted(files):
            zi = zipfile.ZipInfo(p, when)
            zi.create_system = 3
            zi.external_attr = (0o100000 | mode) << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, b, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    open(os.path.join(out, 'twofly-mac.json'), 'wb').write(manifest)
    open(os.path.join(out, 'cod2-mac-launcher.sh'), 'wb').write(launcher)
    total = sum(len(b) for _, b, _ in files)
    print('built %s %s: %d files, %d bytes%s' % (APP, version, len(files), total,
                                                ', icon from %s (%s px)' % (os.path.basename(a.game_exe), '/'.join(map(str, sizes))) if icns else ', no icon'))
    print('  ' + zpath + ' (%d bytes)' % os.path.getsize(zpath))


if __name__ == '__main__':
    sys.exit(main())
