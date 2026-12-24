#!/usr/bin/env python3
"""Turn the CSVs from run_all.sh into SVG charts and a text summary.

    scripts/plot.py results/core-ultra-7-165u docs/img

Standard library only.
"""
import csv
import math
import statistics as st
import sys
from collections import defaultdict
from pathlib import Path
from xml.sax.saxutils import escape

INK, INK2, GRID, AXIS, SURFACE = "#191919", "#666666", "#e7e7e7", "#c2c2c2", "#ffffff"
BLUE, ORANGE, AQUA = "#257de0", "#f47230", "#00b894"
RAMP = ["#cce3fd", "#b6d5f8", "#9dc8f7", "#84b9f3", "#6aabf1", "#519ced", "#338ced",
        "#257de0", "#2370cd", "#1b64be", "#1757ac", "#0f4a96", "#0e3d7e"]


def read(path):
    with open(path) as f:
        return list(csv.DictReader(f))


def kib(v):
    return f"{v / 1024:g} MiB" if v >= 1024 else f"{v:g} KiB"


class Svg:
    def __init__(self, w, h, title, subtitle):
        self.w, self.h, self.out = w, h, []
        self.title = title
        self.text(20, 30, title, size=17, weight=600, fill=INK)
        self.text(20, 50, subtitle, size=12.5)

    def text(self, x, y, s, size=12, anchor="start", fill=INK2, weight=400, extra=""):
        self.out.append(f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" text-anchor="{anchor}" '
                        f'fill="{fill}" font-weight="{weight}" {extra}>{escape(str(s))}</text>')

    def line(self, x1, y1, x2, y2, stroke=GRID, width=1, dash=""):
        d = f' stroke-dasharray="{dash}"' if dash else ""
        self.out.append(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
                        f'stroke="{stroke}" stroke-width="{width}"{d}/>')

    def path(self, pts, stroke):
        d = " ".join(f"{x:.1f},{y:.1f}" for x, y in pts)
        self.out.append(f'<polyline points="{d}" fill="none" stroke="{stroke}" stroke-width="2" '
                        'stroke-linejoin="round" stroke-linecap="round"/>')

    def rect(self, x, y, w, h, fill, r=0, tip=""):
        t = f"<title>{escape(tip)}</title>" if tip else ""
        self.out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
                        f'rx="{r}" fill="{fill}">{t}</rect>')

    def dot(self, x, y, fill, r=4, tip="", opacity=1):
        t = f"<title>{escape(tip)}</title>" if tip else ""
        self.out.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{r}" fill="{fill}" '
                        f'fill-opacity="{opacity}" stroke="{SURFACE}" stroke-width="1">{t}</circle>')

    def legend(self, x, y, items):
        for name, color in items:
            self.line(x, y - 4, x + 18, y - 4, color, 3)
            self.text(x + 24, y, name)
            x += 24 + 7 * len(name) + 24

    def save(self, path):
        path.write_text(
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.w} {self.h}" '
            f'width="{self.w}" height="{self.h}" role="img" aria-label="{escape(self.title)}" '
            'font-family="system-ui, -apple-system, \'Segoe UI\', sans-serif">'
            f'<rect width="100%" height="100%" fill="{SURFACE}"/>' + "\n".join(self.out) + "</svg>\n")


def plot_area(s, box, xs, ys, xticks, yticks, xlabel, ylabel, fmtx=str, fmty=str):
    """Draw axes for box=(left, top, right, bottom); xs and ys map data to pixels."""
    l, t, r, b = box
    for v in yticks:
        s.line(l, ys(v), r, ys(v))
        s.text(l - 8, ys(v) + 4, fmty(v), anchor="end")
    s.line(l, b, r, b, AXIS)
    for v in xticks:
        s.text(xs(v), b + 18, fmtx(v), anchor="middle")
    s.text((l + r) / 2, b + 38, xlabel, anchor="middle")
    s.text(l - 40, t - 12, ylabel)


def scale(d0, d1, p0, p1, log=False):
    f = math.log2 if log else float
    return lambda v: p0 + (f(v) - f(d0)) / (f(d1) - f(d0)) * (p1 - p0)


def sweep(path, title, subtitle, series, xmax, xticks, yticks, ylabel, marks=(), logy=False,
          xlabel="Working set"):
    """series: (name, colour, [(kib, value)])"""
    s = Svg(760, 430, title, subtitle)
    box = (64, 112, 735, 370)
    xs = scale(4, xmax, box[0], box[2], log=True)
    ys = scale(yticks[0], yticks[-1], box[3], box[1], log=logy)
    s.legend(20, 76, [(n, c) for n, c, _ in series])
    plot_area(s, box, xs, ys, xticks, yticks, xlabel, ylabel, fmtx=kib, fmty=lambda v: f"{v:g}")
    for at, label, anchor in marks:
        s.line(xs(at), box[1], xs(at), box[3], INK2, 1.5, "6 4")
        dx = -6 if anchor == "end" else 6
        s.text(xs(at) + dx, box[1] + 12, label, anchor=anchor)
    for name, color, pts in series:
        pts = [(k, v) for k, v in pts if k <= xmax]
        s.path([(xs(k), ys(v)) for k, v in pts], color)
        for k, v in pts:
            s.dot(xs(k), ys(v), color, tip=f"{name}, {kib(k)}: {v:.2f}")
    s.save(path)


def main():
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    col = "cycles_per_op"

    def pts(name, test, field=col):
        return [(int(r["kib"]), float(r[field])) for r in read(src / f"{name}.csv")
                if r["test"] == test]

    cores = [("P-core", BLUE, "p"), ("E-core", ORANGE, "e"), ("LP E-core", AQUA, "lp")]
    l1_ticks = [4, 8, 16, 32, 48, 64, 128, 256]

    # ------------------------------------------------------------ L1 data
    sweep(dst / "dcache-l1.svg", "Load latency jumps the moment data stops fitting in L1d",
          "Random pointer chase, one load per 64-byte line, pinned thread. Median.",
          [(n, c, pts(f"dcache-{k}", "chase")) for n, c, k in cores], 256, l1_ticks,
          [0, 5, 10, 15, 20, 25], "Core cycles per load",
          [(32, "E-core L1d 32 KiB", "end"), (48, "P-core L1d 48 KiB", "start")])
    sweep(dst / "dcache-full.svg", "The whole hierarchy: L1, L2, L3, memory",
          "Same pointer chase in nanoseconds, both axes logarithmic. The LP E-cores have no L3.",
          [(n, c, pts(f"dcache-{k}", "chase", "ns_per_op")) for n, c, k in cores], 65536,
          [4, 16, 64, 256, 1024, 4096, 16384, 65536], [0.5, 1, 2, 4, 8, 16, 32, 64, 128, 256, 512],
          "Nanoseconds per load", logy=True)
    share = [("Sibling and other cores idle", BLUE, "p"),
             ("Same load on SMT sibling", ORANGE, "p-smt"),
             ("Same load on other P-core", AQUA, "p-other")]
    sweep(dst / "dcache-smt.svg", "A busy SMT sibling takes half of your L1d",
          "P-core pointer chase on CPU 0 while a second thread chases its own buffer of the same size.",
          [(n, c, pts(f"dcache-{k}", "chase")) for n, c, k in share], 256, l1_ticks,
          [0, 5, 10, 15, 20, 25], "Core cycles per load",
          [(24, "Half: 24 KiB", "end"), (48, "L1d 48 KiB", "start")], xlabel="Working set per thread")

    # ------------------------------------------------------------ L1 instruction
    sweep(dst / "icache-l1.svg", "Running out of instruction cache, with a control",
          "P-core. Both variants execute the same number of jumps; one packs them into a quarter of the space.",
          [("One jump per 64 bytes", BLUE, pts("icache-p", "jump64")),
           ("Control: one jump per 16 bytes", ORANGE, pts("icache-p", "jump16"))], 256, l1_ticks,
          [0, 1, 2, 3, 4, 5], "Core cycles per block", [(64, "L1i 64 KiB", "end")],
          xlabel="Code size of the 64-byte variant (the control is a quarter of this)")
    sweep(dst / "icache-cores.svg", "Straight-line code hits the same 64 KiB limit on every core type",
          "A block of 4-byte NOPs executed in a loop: no jumps inside, so no branch-predictor effects.",
          [(n, c, pts(f"icache-{k}", "straight")) for n, c, k in cores], 256, l1_ticks,
          [0, 0.05, 0.1, 0.15, 0.2, 0.25, 0.3], "Core cycles per instruction",
          [(64, "L1i 64 KiB", "end")], xlabel="Code size")
    sweep(dst / "icache-smt.svg", "A busy SMT sibling halves your L1i too",
          "P-core, one jump per 64 bytes, while a second thread runs its own copy of the code.",
          [(n, c, pts(f"icache-{k}", "jump64")) for n, c, k in share], 192, l1_ticks[:-1] + [192],
          [0, 2, 4, 6, 8, 10], "Core cycles per block",
          [(32, "Half: 32 KiB", "end"), (64, "L1i 64 KiB", "start")], xlabel="Code size per thread")

    # ------------------------------------------------------------ ping-pong
    rows = read(src / "pingpong.csv")
    lat = {}
    for r in rows:
        a, b, v = int(r["cpu_a"]), int(r["cpu_b"]), float(r["round_trip_ns"])
        lat[a, b] = lat[b, a] = v
    cpus = sorted({a for a, _ in lat})
    s = Svg(760, 640, "What it costs two CPUs to exchange one cache line",
            "Median round trip in nanoseconds. Darker is slower.")
    cell, x0, y0 = 38, 64, 90
    hi, lo = max(lat.values()), min(lat.values())
    for i, a in enumerate(cpus):
        s.text(x0 - 10, y0 + i * cell + cell / 2 + 4, a, anchor="end")
        s.text(x0 + i * cell + cell / 2, y0 - 8, a, anchor="middle")
        for j, b in enumerate(cpus):
            if a == b:
                continue
            f = (lat[a, b] - lo) / (hi - lo)
            step = round(f * (len(RAMP) - 1))
            s.rect(x0 + j * cell, y0 + i * cell, cell - 2, cell - 2, RAMP[step], 2,
                   f"CPU {a} and {b}: {lat[a, b]:.0f} ns")
            s.text(x0 + j * cell + cell / 2 - 1, y0 + i * cell + cell / 2 + 3, f"{lat[a, b]:.0f}",
                   size=10.5, anchor="middle", fill="#ffffff" if step >= 6 else INK)
    s.save(dst / "pingpong.svg")

    # ------------------------------------------------------------ migration
    mig = {(int(r["target"]), int(r["kib"]), int(r["pass"])): float(r["pass_ns_median"]) / 1000
           for r in read(src / "migrate.csv")}
    home = int(read(src / "migrate.csv")[0]["home"])
    targets = sorted({k[0] for k in mig})
    names = {home: "Stay (control)"}
    for t, n in zip([t for t in targets if t != home],
                    ["SMT sibling", "Other P-core", "E-core", "LP E-core"]):
        names[t] = n
    s = Svg(760, 300, "First pass over a 32 KiB buffer after moving to another CPU",
            "Microseconds, median. The buffer was in L1d on CPU 0 before the move.")
    top = max(mig[t, 32, 1] for t in targets)
    for i, t in enumerate(targets):
        y = 80 + i * 40
        v = mig[t, 32, 1]
        w = v / top * 500
        s.text(150, y + 16, f"{names[t]}", anchor="end", fill=INK)
        s.rect(160, y, max(w, 3), 22, BLUE, 3, f"{names[t]}: {v:.1f} us")
        s.text(168 + w, y + 16, f"{v:.1f}")
    s.line(160, 72, 160, 80 + len(targets) * 40 - 10, AXIS)
    s.save(dst / "migrate.svg")

    # ------------------------------------------------------------ placement
    place = defaultdict(list)
    for r in read(src / "placement.csv"):
        place[r["condition"]].append((int(r["round"]), int(r["run"]), float(r["ms"])))
    rounds = 1 + max(rnd for vals in place.values() for rnd, *_ in vals)
    s = Svg(760, 90 + 48 * len(place) + 50, "Fixed work: floating, pinned, and pinned with the core reserved",
            f"Each dot is one run ({max(map(len, place.values()))} per row, {rounds} rounds). Tick: median. Log scale, further left is better.")
    allv = [v for rows_ in place.values() for *_, v in rows_]
    x_hi = max(allv) * 1.05
    ticks = [t for t in (10, 15, 20, 30, 40, 60, 80, 120, 160, 240, 320) if t <= x_hi]
    xs = scale(10, x_hi, 210, 735, log=True)
    bottom = 80 + 48 * len(place)
    for t in ticks:
        s.line(xs(t), 76, xs(t), bottom)
        s.text(xs(t), bottom + 18, t, anchor="middle")
    s.text(472, bottom + 38, "Milliseconds", anchor="middle")
    for i, (name, vals) in enumerate(place.items()):
        y = 100 + i * 48
        s.text(200, y + 4, name, anchor="end", fill=INK)
        for rnd, run, v in vals:
            s.dot(xs(v), y - 10 + rnd * 20 / max(rounds - 1, 1), BLUE, 3, f"{name}, round {rnd}, run {run}: {v:.1f} ms", 0.55)
        m = xs(st.median(v for *_, v in vals))
        s.line(m, y - 18, m, y + 18, INK, 2.5)
    s.save(dst / "placement.svg")

    # ------------------------------------------------------------ thermal
    rows = read(src / "thermal.csv")
    s = Svg(760, 520, "One pinned P-core while the rest of the laptop heats up",
            "Clock of CPU 0 (top) and package temperature (bottom), sampled every half second.")
    end = float(rows[-1]["t_s"])
    xs = scale(0, end, 64, 735)
    phases = defaultdict(list)
    for r in rows:
        phases[r["phase"]].append(float(r["t_s"]))
    for panel, (field, ylabel, yt) in enumerate([("ghz", "GHz", [0, 1, 2, 3, 4, 5]),
                                                 ("pkg_temp_c", "Degrees Celsius", [30, 50, 70, 90, 110])]):
        box = (64, 110 + panel * 205, 735, 255 + panel * 205)
        ys = scale(yt[0], yt[-1], box[3], box[1])
        plot_area(s, box, xs, ys, [t for t in range(0, int(end) + 1, 15)] if panel else [], yt,
                  "Seconds" if panel else "", ylabel)
        for name, ts in phases.items():
            if ts[0] > 1:
                s.line(xs(ts[0]), box[1], xs(ts[0]), box[3], INK2, 1.5, "6 4")
            if not panel:
                s.text((xs(ts[0]) + xs(ts[-1])) / 2, 82, name[0].upper() + name[1:], anchor="middle", fill=INK)
        s.path([(xs(float(r["t_s"])), ys(float(r[field]))) for r in rows], BLUE)
    s.save(dst / "thermal.svg")

    # ------------------------------------------------------------ summary
    print("## Placement (ms)\ncondition,p50,p95,max,preemptions,cpu_changes")
    raw = defaultdict(list)
    for r in read(src / "placement.csv"):
        raw[r["condition"]].append(r)
    for c, rs in raw.items():
        v = sorted(float(r["ms"]) for r in rs)
        print(f"{c},{st.median(v):.1f},{v[int(.95 * (len(v) - 1))]:.1f},{v[-1]:.1f},"
              f"{sum(int(r['preemptions']) for r in rs)},{sum(int(r['cpu_changes']) for r in rs)}")
    print("\n## Placement, median per round")
    for c, vals in place.items():
        print(c, [round(st.median(v for q, _, v in vals if q == k), 1) for k in sorted({q for q, *_ in vals})])
    print("\n## Jitter, median and worst over rounds\ncondition,gaps_per_s,lost_pct,lost_worst,p99_us,p999_us,max_us,cpu_changes")
    raw = defaultdict(list)
    for r in read(src / "jitter.csv"):
        raw[r["condition"]].append(r)
    for c, rs in raw.items():
        def f(k): return [float(r[k]) for r in rs]
        print(f"{c},{st.median(f('gaps_per_s')):.0f},{st.median(f('lost_pct')):.2f},{max(f('lost_pct')):.2f},"
              f"{st.median(f('p99_us')):.1f},"
              # Results recorded before the column existed do not have it.
              f"{format(st.median(f('p999_us')), '.1f') if 'p999_us' in rs[0] else '-'},{max(f('max_us')):.0f},{sum(f('cpu_changes')):.0f}")
    if (src / "latency.csv").exists():
        print("\n## Latency per operation (us), median over rounds, worst max\ncondition,p50,p99,p999,max")
        raw = defaultdict(list)
        for r in read(src / "latency.csv"):
            raw[r["condition"]].append(r)
        for c, rs in raw.items():
            mid = [st.median(float(r[k]) for r in rs) for k in ("p50_us", "p99_us", "p999_us")]
            print(c, *(f"{v:.3f}" for v in mid), f"{max(float(r['max_us']) for r in rs):.0f}", sep=",")
    print("\n## Migration, us per pass\ntarget,kib,pass1,pass2,pass10")
    for (t, k, p), v in mig.items():
        if p == 1:
            print(f"{names[t]},{k},{v:.2f},{mig[t, k, 2]:.2f},{mig[t, k, 10]:.2f}")
    print("\n## Thermal: phase, first 3 s GHz, last 15 s GHz, max C, throttle events")
    for name in phases:
        rs = [r for r in rows if r["phase"] == name]
        g = [float(r["ghz"]) for r in rs]
        print(f"{name},{st.median(g[:6]):.2f},{st.median(g[-30:]):.2f},"
              f"{max(float(r['pkg_temp_c']) for r in rs):.0f},"
              f"{int(rs[-1]['package_throttle_count']) - int(rs[0]['package_throttle_count'])}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main()
