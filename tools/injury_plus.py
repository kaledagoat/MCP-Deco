"""Injury+ deco (the WAZA NEVER CLEAR platform look, saved 2026-12-07) for any selected structure.

1. decorate_with_style tags=["injury"] (density 2.2): keep only its fill / inset bevel (B1) and glowing rim (T2),
   drop its random inside details.
2. Split the selected full blocks into rectangles; in each draw a clean symmetric pattern along its long side:
   inner frame, double-diamond centre with glow, a spine with diamonds shrinking outward, end medallions + bars.
3. Free-hanging bottom edges get a glowing spike fringe; wide ones (>= 150) also get hanging chains with crystals.
Every new piece is No Touch and goes in the decorate's group.

Usage: python tools/injury_plus.py      (decorates the editor selection)
       python tools/injury_plus.py --no-hang  (no spike fringe / chains)
       python tools/injury_plus.py --monster  (the player says it's a monster: eyes lit, no castle features)
Needs the Deco MCP running in Geometry Dash (http://127.0.0.1:47823/mcp).
"""
import json, math, sys, urllib.request
from collections import defaultdict

URL = "http://127.0.0.1:47823/mcp"
Z = {"B5": -5, "B4": -3, "B3": -1, "B2": 1, "B1": 3, "default": 0, "T1": 5, "T2": 7, "T3": 9, "T4": 11}
SOLID_IDS_FULL = None   # full 30x30 blocks are detected by size from get_objects


def call(tool, args):
    def rpc(method, params, i):
        req = urllib.request.Request(URL, data=json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}).encode(),
                                     headers={"Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
        return json.loads(urllib.request.urlopen(req, timeout=180).read())
    rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "injury_plus", "version": "1"}}, 1)
    r = rpc("tools/call", {"name": tool, "arguments": args}, 2)["result"]
    txt = "".join(c.get("text", "") for c in r.get("content", []) if c.get("type") == "text")
    if r.get("isError"): raise SystemExit(f"{tool} failed: {txt[:300]}")
    return txt


def obj(id_, x, y, group, color=None, detail=None, z="T1", order=0, rot=0, sx=1, sy=None, extra=""):
    sy = sx if sy is None else sy
    s = f"1,{id_},2,{x:.1f},3,{y - 90:.1f},121,1,57,{group}"
    if rot: s += f",6,{rot:.1f}"
    if color: s += f",21,{color}"
    if detail: s += f",22,{detail}"
    s += f",24,{Z[z]},25,{order}"
    if sx != 1 or sy != 1: s += f",128,{sx:.3f},129,{sy:.3f}"
    return s + extra


def find_channel(color, blending, opacity=1.0):
    chs = json.loads(call("get_color_channels", {}))
    chs = chs.get("channels", chs)
    for ch in chs:
        if ch.get("color", "").upper() == color.upper() and bool(ch.get("blending")) == blending and abs(ch.get("opacity", 1) - opacity) < 0.02 \
                and not ch.get("copies_channel") and 1 <= ch["channel"] <= 999:
            return ch["channel"]
    used = {ch["channel"] for ch in chs}
    free = next(n for n in range(600, 1000) if n not in used)
    call("set_color_channel", {"channel": free, "color": color, "blending": blending, "opacity": opacity})
    return free


def rectangles(cells):
    """Greedy split of a set of (col,row) cells into rectangles: widest horizontal runs, grown downward."""
    cells = set(cells); out = []
    while cells:
        r0 = max(r for c, r in cells); c0 = min(c for c, r in cells if r == r0)
        c1 = c0
        while (c1 + 1, r0) in cells: c1 += 1
        r1 = r0
        while all((c, r1 - 1) in cells for c in range(c0, c1 + 1)): r1 -= 1
        for c in range(c0, c1 + 1):
            for r in range(r1, r0 + 1): cells.discard((c, r))
        out.append((c0, r1, c1, r0))
    return out


def main():
    hang = "--no-hang" not in sys.argv
    sel = json.loads(call("get_objects", {"source": "selection", "limit": 2000}))["objects"]
    blocks = [o for o in sel if o["kind"] == "solid"]
    if not blocks: raise SystemExit("Select the structure's blocks first.")
    full = [o for o in blocks if abs(o.get("w", 30) - 30) < 0.5 and abs(o.get("h", 30) - 30) < 0.5 and o.get("rotation", 0) % 90 == 0]

    # 1. the injury base
    tags = ["injury"] + (["monster"] if "--monster" in sys.argv else [])
    r = json.loads(call("decorate_with_style", {"tags": tags, "target": "selection", "density": 2.2, "scene_colors": False,
                                                "object_color": True, "parts": {"on_blocks": True, "background": False},
                                                "brief": {"pulses": [], "shapes": [], "colors": {"hot": "#2B55FF"}}}))
    group = r.get("group")
    # every piece the decorate made: its group, around the structure (its answer doesn't list them all)
    bx0 = min(o["x"] for o in blocks) - 200; bx1 = max(o["x"] for o in blocks) + 200
    by0 = min(o["y"] for o in blocks) - 200; by1 = max(o["y"] for o in blocks) + 200
    deco = json.loads(call("get_objects", {"source": "area", "area": {"x1": bx0, "y1": by0, "x2": bx1, "y2": by1}, "limit": 2000}))["objects"]
    deco = [o for o in deco if group in (o.get("groups") or []) and o["kind"] == "deco"]
    placed = {o["uid"] for o in deco}
    FILL_IDS = {211, 251, 259, 266, 273}                                  # see-through fill / inset squares
    GLOW_IDS = {1011, 1012, 1013, 1269, 1270, 1293, 1272, 1271, 1292, 1291, 503, 504, 505, 1273, 1274}   # rim fades
    keep = lambda o: (o.get("z_layer") == "B1" and o["id"] in FILL_IDS) or (o.get("z_layer") == "T2" and o["id"] in GLOW_IDS)
    # only the inside of full blocks gets cleared: spike stacks, eye/slope glows and edge pieces stay
    hazards = [o for o in sel if o["kind"] == "hazard"]
    others = [o for o in blocks if o not in full]
    inside_full = lambda o: any(abs(o["x"] - b["x"]) <= 12 and abs(o["y"] - b["y"]) <= 12 for b in full)
    near = lambda o, objs, d: any(abs(o["x"] - h["x"]) <= d and abs(o["y"] - h["y"]) <= d for h in objs)
    drop = [o["uid"] for o in deco if not keep(o) and inside_full(o) and not near(o, hazards, 18) and not near(o, others, 16)]
    fills = [o for o in deco if o.get("z_layer") == "B1"]
    glow_pieces = [o for o in deco if o.get("z_layer") == "T2"]
    chs = json.loads(call("get_color_channels", {})); chs = {c["channel"]: c for c in chs.get("channels", chs)}
    # solid detail colour: the colour-family channel that isn't additive and isn't see-through
    family = [o.get("color") for o in deco if o.get("color")]
    solid = next((c for c in family if c in chs and not chs[c].get("blending") and chs[c].get("opacity", 1) > 0.95
                  and chs[c].get("color", "").upper() != "#00061C"), None)
    glow = next((o.get("color") for o in glow_pieces if o.get("color") in chs and chs[o["color"]].get("blending")), None)
    bright = find_channel("#2B55FF", True)
    solid = solid or find_channel("#0010D1", False)
    glow = glow or find_channel("#0010D1", True)
    if drop: call("delete_objects", {"uids": drop})
    print(f"injury base: kept {len(placed) - len(drop)} fill/rim pieces, dropped {len(drop)} random details; group {group}")

    # 2. the pattern per rectangle
    # cells measured from the blocks' own positions (not GD's grid), so off-grid structures stay centred
    ox = min(o["x"] for o in full) - 15; oy = min(o["y"] for o in full) - 15
    cells = {(round((o["x"] - 15 - ox) / 30), round((o["y"] - 15 - oy) / 30)) for o in full}
    out = []

    def ln(x1, y1, x2, y2, ch, w, o=8, z="T1"):
        L = math.hypot(x2 - x1, y2 - y1)
        if L < 0.5: return
        rot = -math.degrees(math.atan2(y2 - y1, x2 - x1))
        out.append(obj(1753, (x1 + x2) / 2, (y1 + y2) / 2, group, ch, z=z, order=o, rot=rot if abs(rot) > 0.05 else 0, sx=(L + w * 0.5) / 30, sy=w))

    for c0, r0, c1, r1 in rectangles(cells):
        x0, y0, x1, y1 = ox + c0 * 30, oy + r0 * 30, ox + (c1 + 1) * 30, oy + (r1 + 1) * 30
        W, H = x1 - x0, y1 - y0
        if W < 60 and H < 60: continue
        horiz = W >= H
        L, S = (W, H) if horiz else (H, W)                 # long side, short side
        k = min(S / 30, 2.0) * 0.85                         # pattern scale
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        T = (lambda a, b: (cx + a, cy + b)) if horiz else (lambda a, b: (cx + b, cy + a))   # a along, b across

        def P(points, ch, w, o=8):
            pts = [T(a, b) for a, b in points]
            for p, q in zip(pts, pts[1:]): ln(*p, *q, ch, w, o)

        def diamond(a, ha, hb, ch, w): P([(a, hb), (a + ha, 0), (a, -hb), (a - ha, 0), (a, hb)], ch, w, 9)

        def ring(a, rr, ch, w, n=12): P([(a + rr * math.cos(2 * math.pi * i / n), rr * math.sin(2 * math.pi * i / n)) for i in range(n + 1)], ch, w)

        ia, ib = L / 2 - 9 * k ** 0.5, S / 2 - 7 * k ** 0.5     # inner frame half sizes
        P([(-ia, -ib), (ia, -ib), (ia, ib), (-ia, ib), (-ia, -ib)], solid, 1.0 * k ** 0.5, 7)
        hb = min(6.2 * k, ib - 2)
        diamond(0, hb * 1.6, hb, bright, 1.3 * k ** 0.5); diamond(0, hb * 0.8, hb * 0.5, solid, 1.0 * k ** 0.5)
        out.append(obj(1888, *T(0, 0), group, glow, z="T2", order=3, sx=0.55 * k, sy=0.35 * k))
        end = ia - 12 * k                                     # end medallion position
        q = k ** 0.5
        for s in (-1, 1):
            if end > hb * 1.6 + 10 * k:
                P([(s * hb * 1.6, 0), (s * (end - 5 * k), 0)], solid, 0.8 * q, 7)
                a, h = hb * 1.6 + 12 * k, 4.6 * k
                while a + h * 1.4 < end - 6 * k and h > 1.8 * k:
                    diamond(s * a, h * 1.4, h, bright, 1.0 * q)
                    a += h * 2.8 + 4 * k; h -= 1.0 * k
                # long structures: keep the spine busy - small rings and diamonds in turn up to the end medallion
                alt = 0
                while a + 3 * k < end - 9 * k:
                    if alt % 2 == 0: ring(s * a, 2.4 * k, bright, 0.8 * q, 8)
                    else: diamond(s * a, 2.6 * k, 1.9 * k, bright, 0.8 * q)
                    a += 11 * k; alt += 1
                ring(s * end, 4.6 * k, bright, 1.0 * k ** 0.5); ring(s * end, 1.8 * k, solid, 1.0 * k ** 0.5, 8)
                out.append(obj(1888, *T(s * end, 0), group, glow, z="T2", order=3, sx=0.3 * k))
                for bar in (end + 8 * k, end + 11 * k):
                    if bar < ia - 1: P([(s * bar, -5 * k), (s * bar, 5 * k)], solid, 0.9 * k ** 0.5)

        # bigger structures get more: double frame + corner brackets (2+ blocks thick), rivet rows (2+ thick or
        # 8+ long), rays from the centre and diamond bands above/below the spine (3+ blocks thick)
        big, long_, huge = S >= 60, L >= 240, S >= 90
        if big:
            ja, jb = ia - 4 * q, ib - 4 * q
            P([(-ja, -jb), (ja, -jb), (ja, jb), (-ja, jb), (-ja, -jb)], solid, 0.7 * q, 7)
            cb = min(10 * k, ja * 0.3, jb * 0.6)
            for sa in (-1, 1):
                for sb in (-1, 1):
                    P([(sa * (ja - 3 - cb), sb * (jb - 3)), (sa * (ja - 3), sb * (jb - 3)), (sa * (ja - 3), sb * (jb - 3 - cb))], bright, 0.8 * q)
        if big or long_:
            step, rb = 15 * max(q, 1), ib - 2.2 * q            # rivets ride just inside the inner frame
            n = int((2 * ia - 2 * step) // step)
            for i in range(n + 1):
                a = -ia + step + i * (2 * ia - 2 * step) / max(n, 1)
                for sb in (-1, 1):
                    x, y = T(a, sb * rb)
                    out.append(obj(1753, x, y, group, bright, z="T1", order=9, rot=45, sx=2.2 * q / 30, sy=2.2 * q))
        if huge:
            band = ib * 0.55
            for i in range(16):                                # short rays around the centre diamond
                ang = 2 * math.pi * (i + 0.5) / 16
                cs, sn = math.cos(ang), math.sin(ang)
                r_in = hb * 1.5
                r_out = min(r_in + 7 * k, (band - 3) / max(abs(sn), 0.01))
                if r_out - r_in < 2: continue
                P([(r_in * cs * 1.5, r_in * sn), (r_out * cs * 1.5, r_out * sn)], bright, 0.6 * q)
            for sb in (-1, 1):
                for s in (-1, 1):
                    P([(s * hb * 2.6, sb * band), (s * ia * 0.8, sb * band)], solid, 0.6 * q, 7)
                    a = hb * 2.6 + 9 * k
                    while a < ia * 0.8 - 3 * k:
                        b0, da, db = sb * band, 2.2 * k, 1.6 * k
                        P([(s * a, b0 + db), (s * a + da, b0), (s * a, b0 - db), (s * a - da, b0), (s * a, b0 + db)], bright, 0.7 * q, 9)
                        a += 13 * k

    # 3. hanging detail under free bottom edges (horizontal runs of cells with nothing below)
    if hang:
        runs = defaultdict(list)
        for c, r in cells:
            if (c, r - 1) not in cells: runs[r].append(c)
        for r, cols in runs.items():
            cols.sort(); start = cols[0]
            for i, c in enumerate(cols + [None]):
                if c is None or (i and c != cols[i - 1] + 1):
                    a0, a1, yb = ox + start * 30, ox + (cols[i - 1] + 1) * 30, oy + r * 30
                    x, n = a0 + 6, 0
                    while x <= a1 - 6:
                        big = n % 2 == 0
                        out.append(obj(458, x, yb - (7 if big else 4.5), group, solid, z="T1", order=4, rot=180, sx=0.5 if big else 0.35, sy=0.55 if big else 0.35))
                        out.append(obj(1888, x, yb - (7 if big else 4), group, glow, z="T1", order=2, sx=0.25 if big else 0.16, sy=0.35 if big else 0.22))
                        x += 12; n += 1
                    if a1 - a0 >= 150:
                        for j, fx in enumerate((0.25, 0.5, 0.75)):
                            cxh, yy = a0 + (a1 - a0) * fx, yb - 6
                            for _ in range(3 if j == 1 else 2):
                                out.append(obj(3052, cxh, yy - 7, group, solid, z="T1", order=3, sx=0.55)); yy -= 11.5
                            for cid, od in ((3086, 6), (3087, 7)):
                                out.append(obj(cid, cxh, yy - 6, group, glow, z="T2", order=od, rot=180, sx=0.28, sy=0.34))
                            out.append(obj(1888, cxh, yy - 6, group, glow, z="T2", order=3, sx=0.4))
                    if c is not None: start = c
    n = 0
    for i in range(0, len(out), 400):
        n += len(json.loads(call("paste_objects", {"objects": out[i:i + 400]}))["uids"])
    call("select_objects", {"uids": []})
    print(f"pattern + hanging detail: {n} pieces (channels solid {solid}, bright {bright}, glow {glow})")


if __name__ == "__main__":
    main()
