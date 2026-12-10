#!/usr/bin/env python3
# make_banner.py -- the README banner: every port's icon on a tilted wall, the
# name on a plate in the middle.
#
#   python3 make_banner.py <icons dir> banner.svg [logo.png]
#   rsvg-convert -w 1600 banner.svg -o banner.png      (Avenir Next for the name)
#
# <icons dir>: one 256x256 PNG per port, from its repository (launcher/icon.jpg,
# else icon.jpg or icon.png). Each icon is shown whole at least once; the rest
# of the wall repeats them, never beside the same icon. MIT.
import base64, math, os, random, sys
icons_dir, out_svg = sys.argv[1], sys.argv[2]
logo_png = sys.argv[3] if len(sys.argv) > 3 else None   # an icon beside the name
STYLE = 'logo' if logo_png else 'wordmark'
W, H = 1600, 600
T, P = 88, 102             # tile size, pitch
RX = round(T * 0.22)
ANG = -10.0
icons = sorted(f for f in os.listdir(icons_dir) if f.endswith('.png'))
def uri(path):
    return 'data:image/png;base64,' + base64.b64encode(open(path, 'rb').read()).decode()
# the plate in the middle
PW, PH = 660, 178
px0, py0 = (W - PW) / 2, (H - PH) / 2
a = math.radians(ANG)
cells = []
for j in range(-12, 13):
    for i in range(-20, 21):
        x = i * P + (P / 2 if j % 2 else 0)
        y = j * P
        cx = W / 2 + x * math.cos(a) - y * math.sin(a)
        cy = H / 2 + x * math.sin(a) + y * math.cos(a)
        r = T * 0.72
        if cx < -r or cx > W + r or cy < -r or cy > H + r:
            continue
        h = T * 0.62
        inside = (h + 6 < cx < W - h - 6) and (h + 6 < cy < H - h - 6)
        under = (px0 - h < cx < px0 + PW + h) and (py0 - h < cy < py0 + PH + h)
        cells.append((cx, cy, inside and not under, under))
shown = [c for c in cells if c[2]]
rest = [c for c in cells if not c[2]]
rng = random.Random(32)
order = icons[:]
rng.shuffle(order)
if len(shown) < len(order):
    print('only', len(shown), 'fully visible cells for', len(order), 'icons', file=sys.stderr)
# spread the unique icons over the visible cells in a scattered order
rng.shuffle(shown)
assign = {}
uses = {f: 0 for f in icons}
for k, c in enumerate(shown[:len(order)]):
    assign[c] = order[k]
    uses[order[k]] += 1
# every other cell: the least-used icon that none of its neighbours shows
def near(c, d):
    return (c[0] - d[0]) ** 2 + (c[1] - d[1]) ** 2 < (P * 2.1) ** 2
for c in shown[len(order):] + sorted(rest, key=lambda c: (c[1], c[0])):
    taken = {assign[d] for d in assign if near(c, d)}
    pick = min((f for f in order if f not in taken), key=lambda f: (uses[f], order.index(f)))
    assign[c] = pick
    uses[pick] += 1
data = {f: uri(os.path.join(icons_dir, f)) for f in icons}
o = []
o.append(f'<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="{W}" height="{H}" viewBox="0 0 {W} {H}">')
o.append(f'''<defs>
 <clipPath id="banner"><rect width="{W}" height="{H}" rx="28"/></clipPath>
 <clipPath id="tile"><rect x="{-T/2}" y="{-T/2}" width="{T}" height="{T}" rx="{RX}"/></clipPath>
 <filter id="sh" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="5"/></filter>
 <filter id="psh" x="-20%" y="-40%" width="140%" height="180%"><feGaussianBlur stdDeviation="22"/></filter>
 <linearGradient id="bg" x1="0" y1="0" x2="0" y2="{H}" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#1b2a2c"/><stop offset="1" stop-color="#0c1316"/></linearGradient>
 <radialGradient id="focus" cx="{W/2}" cy="{H/2}" r="{W*0.62}" gradientUnits="userSpaceOnUse">
  <stop offset="0" stop-color="#071012" stop-opacity="0.55"/><stop offset="0.45" stop-color="#071012" stop-opacity="0.18"/>
  <stop offset="0.8" stop-color="#071012" stop-opacity="0.35"/><stop offset="1" stop-color="#071012" stop-opacity="0.75"/></radialGradient>
 <linearGradient id="plate" x1="0" y1="{py0}" x2="0" y2="{py0+PH}" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#16201f" stop-opacity="0.93"/><stop offset="1" stop-color="#0a1012" stop-opacity="0.93"/></linearGradient>
 <linearGradient id="rim" x1="0" y1="{py0}" x2="0" y2="{py0+PH}" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#ffffff" stop-opacity="0.32"/><stop offset="1" stop-color="#ffffff" stop-opacity="0.06"/></linearGradient>
 <linearGradient id="trim" x1="0" y1="{-T/2}" x2="0" y2="{T/2}" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#ffffff" stop-opacity="0.35"/><stop offset="1" stop-color="#ffffff" stop-opacity="0.05"/></linearGradient>
</defs>''')
o.append('<g clip-path="url(#banner)">')
o.append(f'<rect width="{W}" height="{H}" fill="url(#bg)"/>')
for c in cells:
    cx, cy = c[0], c[1]
    o.append(f'<g transform="translate({cx:.1f} {cy:.1f}) rotate({ANG})">'
             f'<rect x="{-T/2}" y="{-T/2+5}" width="{T}" height="{T}" rx="{RX}" fill="#000" fill-opacity="0.5" filter="url(#sh)"/>'
             f'<image x="{-T/2}" y="{-T/2}" width="{T}" height="{T}" preserveAspectRatio="none" clip-path="url(#tile)" xlink:href="{data[assign[c]]}"/>'
             f'<rect x="{-T/2+1}" y="{-T/2+1}" width="{T-2}" height="{T-2}" rx="{RX-1}" fill="none" stroke="url(#trim)" stroke-width="2"/></g>')
o.append(f'<rect width="{W}" height="{H}" fill="url(#focus)"/>')
# the plate: the chip and the name
o.append(f'<rect x="{px0}" y="{py0+14}" width="{PW}" height="{PH}" rx="40" fill="#000" fill-opacity="0.55" filter="url(#psh)"/>')
o.append(f'<rect x="{px0}" y="{py0}" width="{PW}" height="{PH}" rx="40" fill="url(#plate)"/>')
o.append(f'<rect x="{px0+1}" y="{py0+1}" width="{PW-2}" height="{PH-2}" rx="39" fill="none" stroke="url(#rim)" stroke-width="2"/>')
if STYLE == 'logo':
    L = 118
    lx, ly = px0 + 34, py0 + (PH - L) / 2
    o.append(f'<image x="{lx}" y="{ly}" width="{L}" height="{L}" xlink:href="{uri(logo_png)}"/>')
    o.append(f'<text x="{lx + L + 30}" y="{py0 + PH/2 + 29}" font-family="Avenir Next" font-weight="700" font-size="86" letter-spacing="-1" fill="#ffffff">android<tspan fill="#3ddc84">32</tspan></text>')
else:
    o.append(f'<text x="{W/2}" y="{py0 + PH/2 + 34}" text-anchor="middle" font-family="Avenir Next" font-weight="700" font-size="104" letter-spacing="-1.5" fill="#ffffff">android<tspan fill="#3ddc84">32</tspan></text>')
o.append('</g></svg>')
open(out_svg, 'w').write('\n'.join(o))
print(len(cells), 'cells,', len(shown), 'fully visible for', len(icons), 'icons')
