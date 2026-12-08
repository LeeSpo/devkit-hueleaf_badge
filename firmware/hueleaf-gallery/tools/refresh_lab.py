"""Offline EPD037A02 comparisons. No device I/O. See docs/refresh-lab.md."""
import argparse
import ast
import hashlib
import json
from pathlib import Path
import re

W, H = 480, 720
ROW = H // 2                     # native RAM row = one logical column
FRAME = W * ROW
WHITE = bytes([0x11]) * FRAME
BLACK = bytes(FRAME)
INKS = (0, 1, 2, 3, 5, 6)
PALETTE_SHA = '6749c8f5e7d7823da16c9927c0e1451e2806d61f9435c3e8dc3d0ba8b619a918'


def mark(frame, x, y, w, h, ink=0):
    """Synthetic blocks with even y/height, controller-order OTP6 nibbles."""
    assert 0 <= x < x+w <= W and 0 <= y < y+h <= H and not (y % 2 or h % 2)
    fill = bytes([17 * ink]) * (h // 2)
    for col in range(x, x+w):
        start = (W-1-col)*ROW + y//2
        frame[start:start+len(fill)] = fill


def mono_sequence(x, w):
    frames = []
    for y in (80, 120):
        f = bytearray(WHITE)
        mark(f, x, y, w, 38)
        frames.append(bytes(f))
    return frames


def last_difference(a, b):
    """Exclusive end of the last differing byte (zero if identical)."""
    return len(a) - next((n for n, pair in enumerate(zip(reversed(a), reversed(b)))
                          if pair[0] != pair[1]), len(a))


def mono_run(frames, steps=101):
    # Compare a fixed 120-row prefix with an oracle that can end at any 4-row
    # DMA boundary. The latter is a wire-cost bound, not a supported protocol.
    old, ram = None, None
    fixed = adaptive = baseline = skips = clears = fixed_hits = stale = changed = 0
    for i in range(steps):
        target = frames[i % len(frames)]
        if old == target:
            skips += 1
            continue
        clean = old is None or changed % 20 == 0
        if clean:
            # Initial full_clear establishes black; periodic mono_clear white.
            old = BLACK if old is None else WHITE
            clears += 1
            baseline += FRAME
            fixed += FRAME
            adaptive += FRAME
        # old/new per pixel = 2*old + new (0 black, 1 white), two nibbles/byte.
        wanted = bytes(2*a+b for a, b in zip(old, target))
        limit = 120 * ROW
        dirty_end = last_difference(old, target)
        if clean:
            fixed_len = adaptive_len = FRAME
        else:
            tail_ok = wanted[limit:] == ram[limit:]
            eligible = dirty_end <= limit and tail_ok
            fixed_hits += eligible
            stale += dirty_end <= limit and not tail_ok
            fixed_len = limit if eligible else FRAME
            ram_end = last_difference(wanted, ram)
            quantum = 4 * ROW
            adaptive_len = max(quantum, ((max(dirty_end, ram_end)+quantum-1)//quantum)*quantum)
            assert wanted[fixed_len:] == ram[fixed_len:] and wanted[adaptive_len:] == ram[adaptive_len:]
        # By the equality check both hypothetical RAM images now equal wanted.
        ram, old = wanted, target
        changed += 1
        baseline += FRAME
        fixed += fixed_len
        adaptive += adaptive_len
    return dict(requests=steps, identical=skips, clear_planes=clears, full_bytes=baseline,
                fixed_bytes=fixed, oracle_bytes=adaptive, prefix_hits=fixed_hits,
                stale_tail_rejections=stale)


def cards():
    before, after = bytearray(FRAME), bytearray(FRAME)
    for row, a in enumerate(INKS):
        for col, b in enumerate(INKS):
            mark(before, col*80, row*120, 80, 120, a)
            mark(after, col*80, row*120, 80, 120, b)
    # Count from the packed payload, independent of drawing coordinates.
    from collections import Counter
    hist = Counter((a >> 4, b >> 4) for a, b in zip(before, after))
    hist.update((a & 15, b & 15) for a, b in zip(before, after))
    assert len(hist) == 36 and set(hist.values()) == {9600}
    return before, after


def projected_palettes(path, image=None):
    # Only the pinned reference file is parsed; it is never executed.
    from sys import path as search_path
    search_path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/hueleaf-push'))
    import hlformat as fmt
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != PALETTE_SHA:
        raise ValueError('unexpected frame_palettes.dart revision; see refresh-lab.md')
    def values(name):
        return ast.literal_eval(re.search(r'const ' + name + r' = [^\n]*?(\[.*?\]);', data.decode(), re.S)[1])
    def lab(rgb):
        return fmt._oklab(*(fmt._lin(c) for c in rgb))
    palettes, photo = {}, {}
    pixels = []
    if image:
        from PIL import Image, ImageOps
        with Image.open(image) as source:
            thumb = ImageOps.exif_transpose(source).convert('RGB')
            thumb.thumbnail((128, 128), Image.Resampling.LANCZOS)
            pixels = [lab(thumb.getpixel((x, y))) for y in range(thumb.height) for x in range(thumb.width)]

    def score(name, colors):
        if not pixels:
            return
        choices = [lab(c) for c in colors]
        errors = sorted(100 * min(sum((x-y)**2 for x,y in zip(p,q)) for q in choices)**0.5 for p in pixels)
        photo[name] = dict(pixels=len(pixels), mean=round(sum(errors)/len(errors), 2),
                           p95=round(errors[(95*len(errors)+99)//100-1], 2))

    score('OTP-reference', [fmt.INK_RGB[i] for i in INKS])
    for name in ('Fast', 'Qual', 'QualMeasured', 'QualCalibrated'):
        rgb = values('color' + name + 'Palette')
        ids = values('color' + ('Fast' if name == 'Fast' else 'Qual') + 'Candidates')
        nearest = []
        for ink in INKS:
            def distance(code):
                return 100 * sum((a-b)**2 for a,b in zip(lab(fmt.INK_RGB[ink]), lab(rgb[code])))**0.5
            best = min(ids, key=distance)
            nearest.append([best, round(distance(best), 2)])
        palettes[name] = nearest
        score(name, [rgb[code] for code in ids])
    return palettes, photo


def compare_luts(reference):
    from scan_factory_lut import parse_tables
    from itertools import combinations
    upstream = parse_tables(reference.read_text())
    branch = parse_tables((Path(__file__).resolve().parents[1] / 'main/screen_driver/mono_fast.c').read_text())
    pairs = sorted((sum(a != b for a, b in zip(upstream[left], upstream[right])), left, right)
                   for left, right in combinations(upstream, 2))
    return dict(reference_sha256=hashlib.sha256(reference.read_bytes()).hexdigest(),
                branch_matches={name: data == upstream.get(name) for name, data in branch.items()},
                closest_pairs=pairs[:8], table_count=len(upstream))


def phase_roundtrip():
    # Asymmetric pairs ensure swapped nibble order is detected, including at row edges.
    indices = bytes((n % 64 for n in range(W*H)))
    high = bytes(((a >> 3) << 4) | (b >> 3) for a,b in zip(indices[::2], indices[1::2]))
    low = bytes(((a & 7) << 4) | (b & 7) for a,b in zip(indices[::2], indices[1::2]))
    decoded = bytearray()
    for a,b in zip(high, low):
        decoded.extend(((a >> 4)*8+(b >> 4), (a & 15)*8+(b & 15)))
    assert decoded == indices and len(high) == len(low) == FRAME


def run():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--palette', type=Path, help='optional pinned FrameFilm palette file')
    p.add_argument('--image', type=Path, help='optional RGB photo for palette-only comparison (needs --palette)')
    p.add_argument('--reference', type=Path, help='optional FrameFilm hal_epd_370.c for LUT comparison')
    p.add_argument('--cards', type=Path, help='write two standard OTP6 test frames here')
    args = p.parse_args()
    if args.image and not args.palette:
        p.error('--image requires --palette')
    wide, right = mono_sequence(0, W), mono_sequence(456, 24)
    mixed = [wide[0], right[0], right[1], right[0]]
    r = {'mono': {name: mono_run(seq) for name, seq in (
        ('same', right[:1]), ('picker-full', wide), ('cursor-left', mono_sequence(0, 24)),
        ('cursor-center', mono_sequence(228, 24)), ('cursor-right', right), ('wide-to-right', mixed))}}
    # Frames/LUTs/REF for the exact modeled call; no LUT payload for OTP.
    plans = {'OTP': (1,0,1), 'Fast-prepared': (3,2,2), 'Fast-with-clear': (4,3,3),
             'Qual-reset': (2,3,3), 'Qual-with-clear': (3,4,4)}
    r['color'] = {name: {'RAM_frames': n, 'LUTs': l, 'REFs': ref,
                 'wire_ms_at_MHz': {f: round((FRAME*n + 799*l)*8/(f*1000), 3) for f in (2,4,8,40)}}
                 for name,(n,l,ref) in plans.items()}
    phase_roundtrip()
    before, after = cards()
    if args.cards:
        args.cards.mkdir(parents=True, exist_ok=True)
        for name, data in [('before', before), ('after', after)]:
            (args.cards / f'36-{name}.bin').write_bytes(data)
    if args.palette:
        nearest, photo = projected_palettes(args.palette, args.image)
        r['six_nearest_index_distance'] = nearest
        if photo:
            r['photo_proxy'] = photo
    if args.reference:
        r['lut_comparison'] = compare_luts(args.reference)
    print(json.dumps(r, indent=2))


if __name__ == '__main__':
    run()
