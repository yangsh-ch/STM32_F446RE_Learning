"""2-08 thread timing from a Logic 2 raw CSV
(Time, SCL, DISP, SCLK, CS, MOSI, DC, TOUCH, SENSOR) - same probes as 2-07 except
D1 = DISP (PA10, Display thread marker) instead of SDA, D7 = SENSOR (PA8) instead of BUSY.

Frames are decoded like 2-07 frame_timing.py: 8 MOSI bits per byte on SCLK rising edges
while CS is low; a frame = window 21 00 7F 22 00 07 + 1024 data bytes; the page is read
from the first glyph of the title ('T' or 'I').

Per thread pass (marker HIGH; a pass may be pre-empted by a higher-priority thread):
  sensor  = SENSOR rise -> fall, i2c = first -> last SCL edge in it, period = rise -> rise
  display = DISP rise -> fall, split into passes with 1 frame and with 2 frames (page change)
  spi_after_display = DISP fall -> end of the last frame started in that pass
Pre-emption: DISP rises while SENSOR is HIGH (the Sensor thread wakes Display only after
             its marker is LOW, so this is always a touch). The sensor pass and the
             longest SCL gap in it are compared between passes with and without one:
             mbed I2C runs on interrupts, so a transfer goes on while Display has the
             CPU, but the Sensor thread has to run to start the next transfer
Per TOUCH rise:
  wake      = TOUCH rise -> next DISP rise
  latency   = TOUCH rise -> CS fall of the first frame showing the other page
  page sent = TOUCH rise -> end of that frame
  state     = what was going on at the touch: sensor (SENSOR HIGH), display (DISP HIGH),
              dma (a frame was still being sent, DISP LOW), idle (none)"""
import bisect, csv, sys, statistics as st

WINDOW = [0x21, 0x00, 0x7F, 0x22, 0x00, 0x07]
GLYPH_T = [0x01, 0x01, 0x7F, 0x01, 0x01]
GLYPH_I = [0x00, 0x41, 0x7F, 0x41, 0x00]

bytes_ = []                 # (t_cs_fall of its window, window index, dc, value)
win_start, win_end = [], []
touch_rise, scl_edges = [], []
edges = {"disp": ([], []), "sensor": ([], [])}   # (rises, falls)

with open(sys.argv[1], newline="") as f:
    r = csv.reader(f)
    head = next(r)
    if len(head) < 9:
        sys.exit(f"expected 9 columns (Time + 8 channels), got {len(head)}: {head}")
    prev = None
    nbits, val, t_csf, win = 0, 0, None, -1
    for row in r:
        t = float(row[0])
        cur = tuple(int(x) for x in row[1:9])
        if prev is None:
            prev = cur
            continue
        scl, disp, sclk, cs, mosi, dc, touch, sensor = cur
        pscl, pdisp, psclk, pcs, pmosi, pdc, ptouch, psensor = prev
        if scl != pscl:
            scl_edges.append(t)
        if cs != pcs:
            if cs == 0:
                win += 1
                win_start.append(t)
                win_end.append(None)
                t_csf, nbits, val = t, 0, 0
            else:
                win_end[win] = t
        if cs == 0 and sclk == 1 and psclk == 0 and win >= 0:
            val = (val << 1) | pmosi        # MOSI is stable since the falling edge
            nbits += 1
            if nbits == 8:
                bytes_.append((t_csf, win, dc, val))
                nbits, val = 0, 0
        if touch != ptouch and touch == 1:
            touch_rise.append(t)
        for name, now, before in (("disp", disp, pdisp), ("sensor", sensor, psensor)):
            if now != before:
                edges[name][0 if now == 1 else 1].append(t)
        prev = cur

# ---- frames ----
frames = []
i, n = 0, len(bytes_)
while i <= n - len(WINDOW):
    if all(bytes_[i + k][2] == 0 and bytes_[i + k][3] == WINDOW[k] for k in range(len(WINDOW))):
        j = i + len(WINDOW)
        data = []
        while j < n and bytes_[j][2] == 1 and len(data) < 1024:
            data.append(bytes_[j][3])
            j += 1
        page = "TILT" if data[:5] == GLYPH_T else "IMU" if data[:5] == GLYPH_I else None
        frames.append(dict(t0=bytes_[i][0], t1=win_end[bytes_[j - 1][1]], ndata=len(data), page=page))
        i = j
    else:
        i += 1

full = [fr for fr in frames if fr["ndata"] == 1024 and fr["t1"] is not None]
cut = len(frames) - len(full)
print(f"SPI bytes {n}, frames {len(frames)} (complete {len(full)}, cut short {cut}), "
      f"touches {len(touch_rise)}")

def show(name, xs, scale=1e3, unit="ms", prec=3):
    if not xs:
        print(f"{name:34s} n=  0")
        return
    xs = [x * scale for x in xs]
    print(f"{name:34s} n={len(xs):4d}  min {min(xs):9.{prec}f}  median {st.median(xs):9.{prec}f}  "
          f"max {max(xs):9.{prec}f} {unit}")

show("SPI per frame", [fr["t1"] - fr["t0"] for fr in full])

def passes(name):
    rises, falls = edges[name]
    out = []
    for a in rises:
        k = bisect.bisect_right(falls, a)
        if k < len(falls):
            out.append((a, falls[k]))
    return out

def high_at(name, t):
    rises, falls = edges[name]
    k = bisect.bisect_right(rises, t) - 1
    if k < 0:
        return False
    j = bisect.bisect_right(falls, rises[k])
    return j >= len(falls) or falls[j] > t

starts = [fr["t0"] for fr in full]
def frames_in(a, b):
    return bisect.bisect_right(starts, b) - bisect.bisect_left(starts, a)

def i2c_span(a, b):
    lo, hi = bisect.bisect_left(scl_edges, a), bisect.bisect_right(scl_edges, b)
    return scl_edges[hi - 1] - scl_edges[lo] if hi - lo >= 2 else None

# ---- Sensor thread ----
sp = passes("sensor")
print()
show("sensor pass (SENSOR HIGH)", [b - a for a, b in sp])
show("  i2c in the pass", [x for x in (i2c_span(a, b) for a, b in sp) if x])
show("  period (SENSOR rise)", [b - a for a, b in zip(edges["sensor"][0], edges["sensor"][0][1:])])

# ---- Display thread ----
dp = passes("disp")
print()
show("display pass (DISP HIGH)", [b - a for a, b in dp])
show("  1 frame", [b - a for a, b in dp if frames_in(a, b) == 1])
show("  2 frames (page change)", [b - a for a, b in dp if frames_in(a, b) == 2])
after = []
for a, b in dp:
    k = bisect.bisect_right(starts, b) - 1
    if k >= 0 and starts[k] >= a:
        after.append(full[k]["t1"] - b)
show("  SPI end - DISP fall", after)

# ---- Pre-emption: Display starts while Sensor is in its pass ----
disp_rises = edges["disp"][0]
hit, clean = [], []          # (sensor pass length, longest SCL gap in the pass)
for a, b in sp:
    e = scl_edges[bisect.bisect_left(scl_edges, a):bisect.bisect_right(scl_edges, b)]
    if len(e) < 2:
        continue
    item = (b - a, max(y - x for x, y in zip(e, e[1:])))
    pre = bisect.bisect_left(disp_rises, b) - bisect.bisect_right(disp_rises, a)
    (hit if pre > 0 else clean).append(item)
print()
print(f"Sensor passes pre-empted by Display: {len(hit)} of {len(sp)}")
show("  sensor pass, not pre-empted", [x[0] for x in clean], 1e6, "us", 1)
show("  sensor pass, pre-empted", [x[0] for x in hit], 1e6, "us", 1)
show("  longest SCL gap, not pre-empted", [x[1] for x in clean], 1e6, "us", 1)
show("  longest SCL gap, pre-empted", [x[1] for x in hit], 1e6, "us", 1)

# ---- Frames stopped part-way (ABORT_OLD_FRAME) ----
all_starts = [fr["t0"] for fr in frames]
stopped = [k for k, fr in enumerate(frames) if fr["ndata"] < 1024 and k + 1 < len(frames)]
if stopped:
    print(f"\nFrames stopped part-way: {len(stopped)}")
    print(f"{'t [s]':>9} {'data bytes':>11} {'sent for[us]':>13} {'touch->CS HIGH[us]':>19} "
          f"{'CS HIGH->next frame[us]':>24}")
    for k in stopped:
        fr = frames[k]
        j = bisect.bisect_right(touch_rise, fr["t1"]) - 1
        dt = f"{(fr['t1'] - touch_rise[j]) * 1e6:19.1f}" if j >= 0 else "-".rjust(19)
        print(f"{fr['t0']:9.4f} {fr['ndata']:11d} {(fr['t1'] - fr['t0']) * 1e6:13.1f} {dt} "
              f"{(frames[k + 1]['t0'] - fr['t1']) * 1e6:24.1f}")

# ---- Touches ----
def state_at(t):
    s = []
    if high_at("sensor", t):
        s.append("sensor")
    if high_at("disp", t):
        s.append("display")
    if not s:
        k = bisect.bisect_right(all_starts, t) - 1      # stopped frames count too
        if k >= 0 and frames[k]["t1"] is not None and frames[k]["t1"] > t:
            s.append("dma")
    return "+".join(s) or "idle"

paged = [fr for fr in full if fr["page"]]
pstarts = [fr["t0"] for fr in paged]
rows = []
for idx, tr in enumerate(touch_rise):
    k = bisect.bisect_left(pstarts, tr)
    w = bisect.bisect_right(edges["disp"][0], tr)
    wake = edges["disp"][0][w] - tr if w < len(edges["disp"][0]) else None
    lat = sent = None
    if 0 < k < len(paged):
        before = paged[k - 1]["page"]
        nxt = next((fr for fr in paged[k:] if fr["page"] != before), None)
        if nxt:
            lat, sent = nxt["t0"] - tr, nxt["t1"] - tr
    rows.append((idx + 1, tr, wake, lat, sent, state_at(tr)))

if rows:
    print(f"\n{'#':>3} {'t [s]':>9} {'wake[us]':>9} {'latency[us]':>12} {'page sent[us]':>14}  state")
    for num, tr, wake, lat, sent, s in rows:
        f = lambda x, w: "-".rjust(w) if x is None else f"{x * 1e6:{w}.1f}"
        print(f"{num:3d} {tr:9.4f} {f(wake, 9)} {f(lat, 12)} {f(sent, 14)}  {s}")
    states = sorted(set(r[5] for r in rows))
    print()
    for label, col in (("wake", 2), ("latency", 3), ("page sent", 4)):
        show(f"{label}, all", [r[col] for r in rows if r[col] is not None], 1e6, "us", 1)
        for s in states:
            show(f"{label}, {s}", [r[col] for r in rows if r[col] is not None and r[5] == s],
                 1e6, "us", 1)
