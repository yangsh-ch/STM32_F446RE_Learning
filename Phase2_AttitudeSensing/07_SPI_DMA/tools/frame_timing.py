"""2-07 OLED frame timing from a Logic 2 raw CSV
(Time, SCL, SDA, SCLK, CS, MOSI, DC, TOUCH, BUSY).

SPI bytes are decoded by sampling MOSI on each SCLK rising edge while CS is low,
8 bits per byte, so it works with one byte per CS window (mode A) and with one
window per block (modes B and C). DC is read at the 8th bit of each byte.

A frame = commands 21 00 7F 22 00 07 (full-screen window) + 1024 data bytes.
The page is read from the first glyph of the title: 'T' (TILT) or 'I' (IMU).

Per frame:
  spi      = CS fall of the 0x21 byte -> CS rise after the last data byte
  per byte = spi / (6 + data bytes)
Per BUSY HIGH period (PA8, one loop pass):
  busy     = BUSY rise -> BUSY fall, split into normal passes (one frame) and
             page-change passes (two frames: the new page, then the new data)
  i2c      = first -> last SCL edge in the pass (data-ready polling + 12-byte read)
  period   = BUSY rise -> next BUSY rise
  spi_after_busy = BUSY fall -> end of the last frame sent in that pass
                   (> 0 means the SPI was still sending after the CPU had stopped)
Per TOUCH rise:
  latency  = TOUCH rise -> CS fall of the first frame showing the other page
  page sent = TOUCH rise -> end of that frame (the whole new page is in the OLED)
  busy/waiting = BUSY level at the touch"""
import bisect, csv, sys, statistics as st

WINDOW = [0x21, 0x00, 0x7F, 0x22, 0x00, 0x07]
GLYPH_T = [0x01, 0x01, 0x7F, 0x01, 0x01]
GLYPH_I = [0x00, 0x41, 0x7F, 0x41, 0x00]

bytes_ = []                 # (t_cs_fall of its window, window index, dc, value)
win_end = []                # CS rise time of each window
touch_rise, busy_rise, busy_fall, scl_edges = [], [], [], []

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
        scl, sda, sclk, cs, mosi, dc, touch, busy = cur
        pscl, psda, psclk, pcs, pmosi, pdc, ptouch, pbusy = prev
        if scl != pscl:
            scl_edges.append(t)
        if cs != pcs:
            if cs == 0:
                win += 1
                win_end.append(None)
                t_csf, nbits, val = t, 0, 0
            else:
                win_end[win] = t
        # Logic 2 writes one row per change; on an SCLK rise MOSI has been stable
        # since the falling edge, so the previous MOSI value is the sampled bit
        if cs == 0 and sclk == 1 and psclk == 0 and win >= 0:
            val = (val << 1) | pmosi
            nbits += 1
            if nbits == 8:
                bytes_.append((t_csf, win, dc, val))
                nbits, val = 0, 0
        if touch != ptouch and touch == 1:
            touch_rise.append(t)
        if busy != pbusy:
            (busy_rise if busy == 1 else busy_fall).append(t)
        prev = cur

# ---- frames ----
frames = []   # dict(t0, t1, ndata, page)
i, n = 0, len(bytes_)
while i <= n - len(WINDOW):
    if all(bytes_[i + k][2] == 0 and bytes_[i + k][3] == WINDOW[k] for k in range(len(WINDOW))):
        j = i + len(WINDOW)
        data = []
        while j < n and bytes_[j][2] == 1 and len(data) < 1024:
            data.append(bytes_[j][3])
            j += 1
        page = "TILT" if data[:5] == GLYPH_T else "IMU" if data[:5] == GLYPH_I else None
        last_win = bytes_[j - 1][1]
        frames.append(dict(t0=bytes_[i][0], t1=win_end[last_win], ndata=len(data), page=page))
        i = j
    else:
        i += 1

full = [fr for fr in frames if fr["ndata"] == 1024 and fr["t1"] is not None]
print(f"SPI bytes {n}, frames {len(frames)} (complete {len(full)}), "
      f"BUSY periods {len(busy_rise)}, touches {len(touch_rise)}")

def show(name, xs, scale=1e3, unit="ms", prec=3):
    if not xs:
        print(f"{name:30s} n=  0")
        return
    xs = [x * scale for x in xs]
    print(f"{name:30s} n={len(xs):4d}  min {min(xs):9.{prec}f}  median {st.median(xs):9.{prec}f}  "
          f"max {max(xs):9.{prec}f} {unit}")

show("SPI per frame", [fr["t1"] - fr["t0"] for fr in full])
show("SPI per byte", [(fr["t1"] - fr["t0"]) / (len(WINDOW) + 1024) for fr in full], 1e6, "us")

# ---- BUSY periods ----
pairs = []
for tr in busy_rise:
    k = bisect.bisect_right(busy_fall, tr)
    if k < len(busy_fall):
        pairs.append((tr, busy_fall[k]))
starts_all = [fr["t0"] for fr in full]
def frames_in(a, b):
    return bisect.bisect_right(starts_all, b) - bisect.bisect_left(starts_all, a)
def i2c_span(a, b):
    lo, hi = bisect.bisect_left(scl_edges, a), bisect.bisect_right(scl_edges, b)
    return scl_edges[hi - 1] - scl_edges[lo] if hi - lo >= 2 else None
show("busy (BUSY HIGH)", [b - a for a, b in pairs])
show("  normal pass (1 frame)", [b - a for a, b in pairs if frames_in(a, b) == 1])
show("  page-change pass (2 frames)", [b - a for a, b in pairs if frames_in(a, b) == 2])
show("  i2c, normal pass", [x for x in (i2c_span(a, b) for a, b in pairs if frames_in(a, b) == 1) if x])
show("  i2c, page-change pass", [x for x in (i2c_span(a, b) for a, b in pairs if frames_in(a, b) == 2) if x])
show("loop period (BUSY rise)", [b - a for a, b in zip(busy_rise, busy_rise[1:])])

starts = [fr["t0"] for fr in full]
after = []
for a, b in pairs:
    # last complete frame that started inside this busy period
    k = bisect.bisect_right(starts, b) - 1
    if k >= 0 and starts[k] >= a:
        after.append(full[k]["t1"] - b)
show("SPI end - BUSY fall", after)

# ---- touch latency ----
def busy_at(t):
    k = bisect.bisect_right(busy_rise, t) - 1
    if k < 0:
        return False
    j = bisect.bisect_right(busy_fall, busy_rise[k])
    return j >= len(busy_fall) or busy_fall[j] > t

paged = [fr for fr in full if fr["page"]]
pstarts = [fr["t0"] for fr in paged]
rows = []
for idx, tr in enumerate(touch_rise):
    k = bisect.bisect_left(pstarts, tr)
    if k == 0 or k >= len(paged):
        rows.append((idx + 1, tr, None, None, busy_at(tr)))
        continue
    before = paged[k - 1]["page"]
    nxt = next((fr for fr in paged[k:] if fr["page"] != before), None)
    rows.append((idx + 1, tr, None if nxt is None else nxt["t0"] - tr,
                 None if nxt is None else nxt["t1"] - tr, busy_at(tr)))

if rows:
    print(f"\n{'#':>3} {'t [s]':>9} {'latency[us]':>12} {'page sent[us]':>14}  touched while")
    for num, tr, lat, sent, b in rows:
        ls = "-".rjust(12) if lat is None else f"{lat * 1e6:12.1f}"
        ss = "-".rjust(14) if sent is None else f"{sent * 1e6:14.1f}"
        print(f"{num:3d} {tr:9.4f} {ls} {ss}  {'busy' if b else 'waiting'}")
    for label, col in (("latency", 2), ("page sent", 3)):
        for name, keep in (("all", lambda b: True), ("touched while waiting", lambda b: not b),
                           ("touched while busy", lambda b: b)):
            show(f"{label}, {name}", [x[col] for x in rows if x[col] is not None and keep(x[4])],
                 1e6, "us", 1)
