"""
make_map.py - offline map tiles for maxmesh (T-Deck MAX e-paper) from OpenStreetMap data.

Map data (c) OpenStreetMap contributors, available under the Open Database Licence (ODbL).
Get a regional extract (.osm.pbf) from https://download.geofabrik.de/ (bulk downloads are allowed there;
do NOT scrape the openstreetmap.org tile servers).

  python make_map.py --pbf washington-latest.osm.pbf --pbf idaho-latest.osm.pbf \
      --center 47.716,-117.425 --radius 40 --detail-radius 15 --zmin 8 --zmax 15 --out mapout

Writes  <out>/maps/<z>/<x>/<y>.bin  (256x256, 1 bit/pixel, 1 = black, MSB first; all-white tiles skipped)
and     <out>/maps/info.txt          ("zmin zmax lat lon"), plus <out>/preview_z<z>.png for checking.
Copy the "maps" folder to the root of the microSD card (or use sd_upload.py over USB).

Needs: pip install osmium pillow numpy
"""
import argparse, math, os, sys, time
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

try:
    import osmium
except ImportError:
    sys.exit("pyosmium missing: python -m pip install osmium")

# ---------------------------------------------------------------- projection
def project(lat, lon, z):
    n = 256.0 * (1 << z)
    lat = np.clip(lat, -85.0511, 85.0511)
    x = (lon + 180.0) / 360.0 * n
    r = np.radians(lat)
    y = (1.0 - np.log(np.tan(r) + 1.0 / np.cos(r)) / math.pi) / 2.0 * n
    return x, y

# ---------------------------------------------------------------- feature classes
ROAD = {  # class -> (first zoom, widths by zoom offset from 8 .. 15+, cased)
    "motorway":    (8,  [2, 2, 2, 3, 3, 5, 7, 9]),
    "trunk":       (8,  [1, 2, 2, 3, 3, 5, 7, 9]),
    "primary":     (9,  [1, 1, 2, 2, 3, 4, 6, 8]),
    "secondary":   (10, [1, 1, 1, 2, 2, 3, 5, 7]),
    "tertiary":    (11, [1, 1, 1, 1, 2, 3, 4, 6]),
    "minor":       (13, [1, 1, 1, 1, 1, 1, 2, 5]),   # residential / unclassified / living_street / road
    "service":     (15, [1, 1, 1, 1, 1, 1, 1, 2]),
    "path":        (14, [1, 1, 1, 1, 1, 1, 1, 1]),   # track / path / footway / cycleway / bridleway (dashed)
}
HWY = {"motorway": "motorway", "motorway_link": "motorway", "trunk": "trunk", "trunk_link": "trunk",
       "primary": "primary", "primary_link": "primary", "secondary": "secondary", "secondary_link": "secondary",
       "tertiary": "tertiary", "tertiary_link": "tertiary", "residential": "minor", "unclassified": "minor",
       "living_street": "minor", "road": "minor", "service": "service", "track": "path", "path": "path",
       "footway": "path", "cycleway": "path", "bridleway": "path"}
WATER_AREA = {("natural", "water"), ("landuse", "reservoir"), ("landuse", "basin"), ("waterway", "riverbank"),
              ("water", None)}
PLACES = {"city": (8, 13, 3), "town": (10, 14, 2), "village": (11, 15, 1), "suburb": (12, 15, 1),
          "hamlet": (13, 15, 0), "neighbourhood": (14, 15, 0)}   # first z, last z, size class


class Collector(osmium.SimpleHandler):
    def __init__(self, bbox):
        super().__init__()
        self.s, self.w, self.n, self.e = bbox
        self.lines = []      # (kind, name, lats, lons)
        self.areas = []      # list of rings (lats, lons) - water
        self.places = []     # (kind, name, lat, lon)

    def _inside(self, lats, lons):
        return not (lats.max() < self.s or lats.min() > self.n or lons.max() < self.w or lons.min() > self.e)

    def node(self, n):
        p = n.tags.get("place")
        if p in PLACES and "name" in n.tags:
            la, lo = n.location.lat, n.location.lon
            if self.s <= la <= self.n and self.w <= lo <= self.e:
                self.places.append((p, n.tags["name"], la, lo))

    def way(self, w):
        t = w.tags
        kind = None
        h = t.get("highway")
        if h in HWY: kind = HWY[h]
        elif t.get("railway") == "rail" and t.get("service") is None: kind = "rail"
        elif t.get("waterway") in ("river", "canal"): kind = "river"
        elif t.get("waterway") == "stream": kind = "stream"
        if kind is None: return
        try:
            pts = [(nd.lat, nd.lon) for nd in w.nodes]
        except osmium.InvalidLocationError:
            return
        if len(pts) < 2: return
        a = np.array(pts)
        if not self._inside(a[:, 0], a[:, 1]): return
        self.lines.append((kind, t.get("name", "") if kind not in ("path", "service") else "", a[:, 0], a[:, 1]))

    def area(self, a):
        t = a.tags
        is_water = t.get("natural") == "water" or t.get("landuse") in ("reservoir", "basin") or \
                   t.get("waterway") == "riverbank" or "water" in t and t.get("natural") is None and t.get("water")
        if not is_water: return
        try:
            for outer in a.outer_rings():
                ring = np.array([(nd.lat, nd.lon) for nd in outer])
                if len(ring) < 3 or not self._inside(ring[:, 0], ring[:, 1]): continue
                holes = [np.array([(nd.lat, nd.lon) for nd in inner]) for inner in a.inner_rings(outer)]
                self.areas.append((ring, holes))
        except osmium.InvalidLocationError:
            pass


ABBR = [("North ", "N "), ("South ", "S "), ("East ", "E "), ("West ", "W "), (" Street", " St"),
        (" Avenue", " Ave"), (" Road", " Rd"), (" Boulevard", " Blvd"), (" Drive", " Dr"), (" Lane", " Ln"),
        (" Court", " Ct"), (" Place", " Pl"), (" Highway", " Hwy"), (" Parkway", " Pkwy"), (" Circle", " Cir"),
        (" Terrace", " Ter"), (" Trail", " Trl"), (" Loop", " Lp"), (" Northwest", " NW"), (" Northeast", " NE"),
        (" Southwest", " SW"), (" Southeast", " SE"), (" North", " N"), (" South", " S"), (" East", " E"), (" West", " W")]
def short(name):
    for a, b in ABBR:
        name = name.replace(a, b)
    return name


def load_font(size, bold=False):
    for name in (["arialbd.ttf", "DejaVuSans-Bold.ttf"] if bold else ["arial.ttf", "DejaVuSans.ttf"]):
        for d in ("C:/Windows/Fonts", "/usr/share/fonts/truetype/dejavu", "/Library/Fonts"):
            p = os.path.join(d, name)
            if os.path.exists(p): return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--pbf", action="append", required=True)
    ap.add_argument("--center", required=True, help="lat,lon")
    ap.add_argument("--radius", type=float, default=40, help="km (all zoom levels)")
    ap.add_argument("--detail-radius", type=float, default=15, help="km for the highest zoom")
    ap.add_argument("--zmin", type=int, default=8)
    ap.add_argument("--zmax", type=int, default=15)
    ap.add_argument("--out", default="mapout")
    args = ap.parse_args()

    clat, clon = map(float, args.center.split(","))
    def bbox(r):
        dlat = r / 111.32
        dlon = r / (111.32 * math.cos(math.radians(clat)))
        return (clat - dlat, clon - dlon, clat + dlat, clon + dlon)
    s, w, n, e = bbox(args.radius + 3)           # a little margin so lines leaving the area are drawn

    import pickle
    cache = os.path.join(args.out, f"cache_{clat:.4f}_{clon:.4f}_{args.radius:g}.pkl")
    col = Collector((s, w, n, e))
    if os.path.exists(cache):
        col.lines, col.areas, col.places = pickle.load(open(cache, "rb"))
        print(f"using cached OSM data {cache}")
    else:
        for p in args.pbf:
            t0 = time.time()
            print(f"reading {p} ...", flush=True)
            col.apply_file(p, locations=True, idx="flex_mem")
            print(f"  {time.time() - t0:.0f} s: {len(col.lines)} lines, {len(col.areas)} water areas, {len(col.places)} places", flush=True)
        os.makedirs(args.out, exist_ok=True)
        pickle.dump((col.lines, col.areas, col.places), open(cache, "wb"))

    Z = args.zmax
    # project everything once at zmax
    lines = []
    for kind, name, la, lo in col.lines:
        x, y = project(la, lo, Z)
        lines.append((kind, name, np.stack([x, y], 1)))
    areas = []
    for ring, holes in col.areas:
        x, y = project(ring[:, 0], ring[:, 1], Z)
        hs = []
        for h in holes:
            if len(h) >= 3:
                hx, hy = project(h[:, 0], h[:, 1], Z); hs.append(np.stack([hx, hy], 1))
        areas.append((np.stack([x, y], 1), hs))
    places = []
    for kind, name, la, lo in col.places:
        x, y = project(np.array([la]), np.array([lo]), Z)
        places.append((kind, name, x[0], y[0]))
    lb = np.array([[c[:, 0].min(), c[:, 1].min(), c[:, 0].max(), c[:, 1].max()] for _, _, c in lines]) if lines else np.zeros((0, 4))
    ab = np.array([[c[:, 0].min(), c[:, 1].min(), c[:, 0].max(), c[:, 1].max()] for c, _ in areas]) if areas else np.zeros((0, 4))

    fonts = {(sz, b): load_font(sz, b) for sz in (10, 11, 12, 13, 14, 16) for b in (False, True)}
    out = os.path.join(args.out, "maps")
    os.makedirs(out, exist_ok=True)
    total_tiles = 0
    CH = 4          # tiles per chunk side
    M = 48          # margin (px) so labels/lines crossing chunk edges are drawn consistently

    order = ["path", "service", "minor", "stream", "tertiary", "secondary", "primary", "trunk", "motorway"]
    for z in range(args.zmin, Z + 1):
        t0 = time.time()
        sc = 2.0 ** (z - Z)
        r = args.detail_radius if z == Z else args.radius
        bs, bw, bn, be = bbox(r)
        x0, y1 = project(np.array([bs]), np.array([bw]), z)
        x1, y0 = project(np.array([bn]), np.array([be]), z)
        tx0, tx1 = int(x0[0] // 256), int(x1[0] // 256)
        ty0, ty1 = int(y0[0] // 256), int(y1[0] // 256)
        preview = None
        if z == min(Z, args.zmin + 4):
            preview = Image.new("1", ((tx1 - tx0 + 1) * 256, (ty1 - ty0 + 1) * 256), 1)
        nt = 0
        for cy in range(ty0, ty1 + 1, CH):
            for cx in range(tx0, tx1 + 1, CH):
                ox, oy = cx * 256 - M, cy * 256 - M          # chunk origin in global px at z
                size = CH * 256 + 2 * M
                img = Image.new("L", (size, size), 255)
                d = ImageDraw.Draw(img)
                d.fontmode = "1"
                # chunk bounds in zmax px for selecting features
                qx0, qy0 = ox / sc, oy / sc
                qx1, qy1 = (ox + size) / sc, (oy + size) / sc
                def sel(b):
                    if not len(b): return []
                    return np.nonzero((b[:, 2] >= qx0) & (b[:, 0] <= qx1) & (b[:, 3] >= qy0) & (b[:, 1] <= qy1))[0]
                tr = lambda c: [(float(px * sc - ox), float(py * sc - oy)) for px, py in c]

                # water: dithered fill, outline at higher zoom
                wmask = Image.new("L", (size, size), 0)
                wd = ImageDraw.Draw(wmask)
                for i in sel(ab):
                    ring, holes = areas[i]
                    pts = tr(ring)
                    if len(pts) >= 3: wd.polygon(pts, fill=255)
                    for h in holes:
                        hp = tr(h)
                        if len(hp) >= 3: wd.polygon(hp, fill=0)
                wm = np.array(wmask) > 0
                if wm.any():
                    yy, xx = np.mgrid[0:size, 0:size]
                    pat = ((xx + oy + yy + ox) % 3 == 0)     # light diagonal hatch, fixed to the map grid
                    a = np.array(img); a[wm & pat] = 0; img = Image.fromarray(a); d = ImageDraw.Draw(img); d.fontmode = "1"
                    if z >= 11:
                        for i in sel(ab):
                            pts = tr(areas[i][0])
                            if len(pts) >= 3: d.line(pts + [pts[0]], fill=0, width=1)
                # rivers
                rw = {9: 1, 10: 1, 11: 2, 12: 2, 13: 3, 14: 4, 15: 5}
                idx = sel(lb)
                for i in idx:
                    kind, _, c = lines[i]
                    if kind == "river" and z >= 9: d.line(tr(c), fill=0, width=rw.get(z, 5))
                    elif kind == "stream" and z >= 13: d.line(tr(c), fill=0, width=1)
                # roads: casings (black, wide) then centres (white) for cased widths, minor first
                for pass_ in (0, 1):
                    for k in order:
                        if k in ("stream",): continue
                        first, widths = ROAD[k]
                        if z < first: continue
                        wdt = widths[min(max(z - 8, 0), 7)]
                        cased = wdt >= 5
                        for i in idx:
                            kind, _, c = lines[i]
                            if kind != k: continue
                            p = tr(c)
                            if pass_ == 0:
                                if k == "path":
                                    for j in range(0, len(p) - 1, 2): d.line(p[j:j + 2], fill=0, width=1)   # dashed-ish
                                else:
                                    d.line(p, fill=0, width=wdt, joint="curve")
                            elif cased:
                                d.line(p, fill=255, width=wdt - 3, joint="curve")
                # railways: thin line with cross ticks
                if z >= 11:
                    for i in idx:
                        kind, _, c = lines[i]
                        if kind != "rail": continue
                        p = tr(c); d.line(p, fill=0, width=1)
                        for j in range(len(p) - 1):
                            (xa, ya), (xb, yb) = p[j], p[j + 1]
                            L = math.hypot(xb - xa, yb - ya)
                            if L < 1: continue
                            nx, ny = -(yb - ya) / L * 2, (xb - xa) / L * 2
                            for t in np.arange(0, L, 8):
                                px, py = xa + (xb - xa) * t / L, ya + (yb - ya) * t / L
                                d.line([(px - nx, py - ny), (px + nx, py + ny)], fill=0, width=1)
                # street names (z >= 15: named roads; z 14: bigger roads), along the longest segment
                taken = []
                if z >= 14:
                    seen = set()
                    cands = {}
                    for i in idx:
                        kind, name, c = lines[i]
                        if not name: continue
                        if z == 14 and kind not in ("motorway", "trunk", "primary", "secondary", "tertiary"): continue
                        p = tr(c)
                        # longest run of segments that keeps roughly the same direction (within ~12 degrees)
                        j = 0
                        while j < len(p) - 1:
                            k = j + 1
                            a0 = math.atan2(p[k][1] - p[j][1], p[k][0] - p[j][0])
                            while k + 1 < len(p):
                                a1 = math.atan2(p[k + 1][1] - p[k][1], p[k + 1][0] - p[k][0])
                                if abs((a1 - a0 + math.pi) % (2 * math.pi) - math.pi) > 0.21: break
                                k += 1
                            L = math.hypot(p[k][0] - p[j][0], p[k][1] - p[j][1])
                            mx, my = (p[j][0] + p[k][0]) / 2, (p[j][1] + p[k][1]) / 2
                            if 0 <= mx < size and 0 <= my < size and L > cands.get(name, (0,))[0]:
                                cands[name] = (L, p[j], p[k])
                            j = k
                    for name, (best, pa, pb) in sorted(cands.items(), key=lambda kv: -kv[1][0]):
                        f = fonts[(11, True)]
                        label = short(name)
                        tw = d.textlength(label, font=f)
                        if best < tw + 8: continue
                        name = label
                        (xa, ya), (xb, yb) = pa, pb
                        ang = math.degrees(math.atan2(yb - ya, xb - xa))
                        if ang > 90: ang -= 180
                        if ang < -90: ang += 180
                        mx, my = (xa + xb) / 2, (ya + yb) / 2
                        lab = Image.new("L", (int(tw) + 8, 18), 0)
                        ld = ImageDraw.Draw(lab)
                        ld.fontmode = "1"                       # crisp pixels, no grey edges
                        ld.text((4, 2), name, font=f, fill=255)
                        halo = lab.filter(ImageFilter.MaxFilter(5))
                        if abs(ang) > 2:
                            lab = lab.rotate(-ang, expand=True, resample=Image.NEAREST)
                            halo = halo.rotate(-ang, expand=True, resample=Image.NEAREST)
                        bx, by = int(mx - lab.width / 2), int(my - lab.height / 2)
                        box = (bx, by, bx + lab.width, by + lab.height)
                        if box[0] < M or box[1] < M or box[2] > size - M or box[3] > size - M: continue   # would be cut at the chunk edge
                        if any(not (box[2] < b[0] or box[0] > b[2] or box[3] < b[1] or box[1] > b[3]) for b in taken): continue
                        ta, ha = np.array(lab) > 127, np.array(halo) > 127
                        a = np.array(img)
                        sx0, sy0 = max(bx, 0), max(by, 0)
                        sx1, sy1 = min(bx + lab.width, size), min(by + lab.height, size)
                        if sx1 <= sx0 or sy1 <= sy0: continue
                        reg = a[sy0:sy1, sx0:sx1]
                        reg[ha[sy0 - by:sy1 - by, sx0 - bx:sx1 - bx]] = 255     # halo
                        reg[ta[sy0 - by:sy1 - by, sx0 - bx:sx1 - bx]] = 0       # text
                        img = Image.fromarray(a); d = ImageDraw.Draw(img); d.fontmode = "1"
                        taken.append(box); seen.add(name)
                # place names
                for kind, name, px, py in places:
                    fz, lz, cls = PLACES[kind]
                    if not (fz <= z <= lz): continue
                    x, y = px * sc - ox, py * sc - oy
                    if not (-100 < x < size + 100 and -50 < y < size + 50): continue
                    f = fonts[({3: 16, 2: 14, 1: 12, 0: 11}[cls], cls >= 2)]
                    tw = d.textlength(name, font=f)
                    box = (x - tw / 2 - 3, y - 9, x + tw / 2 + 3, y + 9)
                    if box[0] < M or box[1] < M or box[2] > size - M or box[3] > size - M: continue
                    if any(not (box[2] < b[0] or box[0] > b[2] or box[3] < b[1] or box[1] > b[3]) for b in taken): continue
                    d.text((x - tw / 2, y - 8), name, font=f, fill=0, stroke_width=2, stroke_fill=255)
                    taken.append(box)

                # cut into tiles
                a = np.array(img) < 128
                for j in range(CH):
                    for i in range(CH):
                        tx, ty = cx + i, cy + j
                        if tx > tx1 or ty > ty1: continue
                        t = a[M + j * 256:M + (j + 1) * 256, M + i * 256:M + (i + 1) * 256]
                        if preview is not None:
                            preview.paste(Image.fromarray(~t), ((tx - tx0) * 256, (ty - ty0) * 256))
                        if not t.any(): continue
                        p = os.path.join(out, str(z), str(tx))
                        os.makedirs(p, exist_ok=True)
                        with open(os.path.join(p, f"{ty}.bin"), "wb") as fh:
                            fh.write(np.packbits(t, axis=1).tobytes())
                        nt += 1
        total_tiles += nt
        print(f"z{z}: {nt} tiles ({(tx1 - tx0 + 1) * (ty1 - ty0 + 1)} in area) {time.time() - t0:.0f} s", flush=True)
        if preview is not None:
            pv = os.path.join(args.out, f"preview_z{z}.png"); preview.save(pv); print("  preview:", pv)
    with open(os.path.join(out, "info.txt"), "w") as fh:
        fh.write(f"{args.zmin} {Z} {clat:.5f} {clon:.5f}\n")
    with open(os.path.join(out, "ATTRIBUTION.txt"), "w") as fh:
        fh.write("Map data (c) OpenStreetMap contributors, ODbL - https://www.openstreetmap.org/copyright\n")
    print(f"done: {total_tiles} tiles, {total_tiles * 8 // 1024} MB in {out}")


if __name__ == "__main__":
    main()
