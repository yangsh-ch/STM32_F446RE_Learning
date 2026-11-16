"""2-06 touch-to-redraw latency from a Logic 2 raw CSV
(Time, SCL, SDA, SCLK, CS, MOSI, DC, TOUCH).

SPI bytes are decoded by sampling MOSI on each SCLK rising edge while CS is low.
A page change starts with oled_clear(): commands 21 00 7F 22 00 07, the only
place in 06_main.cpp that sets this full-screen window (draw_title() sets it
right after the clear, also only on a page change).

Per TOUCH rising edge:
  latency  = TOUCH rise -> CS fall of the first byte of that 21 00 7F 22 00 07
  idle     = time since the last bus edge (SCL or CS) before the touch;
             about 0 means the touch came while the loop was busy
  pressed  = how long TOUCH stayed high"""
import csv, sys, statistics as st

PAGE_CHANGE = [0x21, 0x00, 0x7F, 0x22, 0x00, 0x07]

bytes_ = []          # (t_cs_fall, dc, value)
touch_rise, touch_fall, bus_edges = [], [], []

with open(sys.argv[1], newline="") as f:
    r = csv.reader(f); next(r)
    prev = None
    bits, t_csf = [], None
    for row in r:
        t = float(row[0])
        scl, sda, sclk, cs, mosi, dc, touch = (int(x) for x in row[1:8])
        if prev is None:
            prev = (scl, sda, sclk, cs, mosi, dc, touch)
            continue
        pscl, psda, psclk, pcs, pmosi, pdc, ptouch = prev
        if scl != pscl:
            bus_edges.append(t)
        if cs != pcs:
            bus_edges.append(t)
            if cs == 0:
                bits, t_csf = [], t
            else:
                if len(bits) >= 8:
                    v = 0
                    for b in bits[:8]:
                        v = (v << 1) | b
                    bytes_.append((t_csf, dc, v))
        # Logic 2 writes one row per change; on an SCLK rise MOSI has been stable
        # since the falling edge, so the previous MOSI value is the sampled bit
        if cs == 0 and sclk == 1 and psclk == 0:
            bits.append(pmosi)
        if touch != ptouch:
            (touch_rise if touch == 1 else touch_fall).append(t)
        prev = (scl, sda, sclk, cs, mosi, dc, touch)

# start times of every page-change sequence
changes = []
for i in range(len(bytes_) - len(PAGE_CHANGE) + 1):
    if all(bytes_[i + k][1] == 0 and bytes_[i + k][2] == PAGE_CHANGE[k]
           for k in range(len(PAGE_CHANGE))):
        changes.append(bytes_[i][0])

print(f"SPI bytes {len(bytes_)}, touches {len(touch_rise)}, page changes {len(changes)}")

lat, rows = [], []
for i, tr in enumerate(touch_rise):
    nxt = next((c for c in changes if c > tr), None)
    prev_edge = max((e for e in bus_edges if e < tr), default=None)
    fall = next((x for x in touch_fall if x > tr), None)
    l = None if nxt is None else nxt - tr
    if l is not None:
        lat.append(l)
    rows.append((i + 1, tr, l, None if prev_edge is None else tr - prev_edge,
                 None if fall is None else fall - tr))

def fmt(x, scale, width, prec):
    return "-".rjust(width) if x is None else f"{x * scale:{width}.{prec}f}"

print(f"{'#':>3} {'t [s]':>9} {'latency[us]':>12} {'idle[ms]':>9} {'pressed[ms]':>12}")
for n, tr, l, idle, pr in rows:
    print(f"{n:3d} {tr:9.4f} {fmt(l, 1e6, 12, 1)} {fmt(idle, 1e3, 9, 3)} {fmt(pr, 1e3, 12, 1)}")

if lat:
    xs = [x * 1e6 for x in lat]
    print(f"latency n={len(xs)}  min {min(xs):.1f}  median {st.median(xs):.1f}  "
          f"mean {st.mean(xs):.1f}  max {max(xs):.1f} us")
    # idle ~0 = the loop was busy (I2C/SPI) when the touch came
    for name, keep in (("touched while waiting", lambda i: i > 0.1e-3),
                       ("touched while busy", lambda i: i <= 0.1e-3)):
        sel = [l * 1e6 for _, _, l, i, _ in rows if l is not None and i is not None and keep(i)]
        if sel:
            print(f"  {name}: n={len(sel)}  min {min(sel):.1f}  max {max(sel):.1f} us")
