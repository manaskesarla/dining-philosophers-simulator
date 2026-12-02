"""Render the report figures from bench.csv, bypass_sweep.csv and deadlock_gap.csv.
Usage: python3 docs/results/plot.py OUTPUT_DIR   (run from the repository root)"""
import csv, sys, os
from collections import defaultdict
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

out = sys.argv[1] if len(sys.argv) > 1 else "docs/results"
INK, MUTED, GRID = "#0b0b0b", "#52514e", "#e4e3df"
BLUE, ORANGE = "#2a78d6", "#eb6834"
plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 9, "axes.edgecolor": MUTED,
                     "axes.labelcolor": INK, "xtick.color": MUTED, "ytick.color": MUTED,
                     "axes.spines.top": False, "axes.spines.right": False})
POL = ["fifo", "bypass", "hierarchy", "waiter", "naive"]
LABEL = {"fifo": "Strict\nFIFO", "bypass": "Bounded\nbypass", "hierarchy": "Resource\nhierarchy",
         "waiter": "Waiter\n(N-1)", "naive": "Naive +\nrecovery"}

rows = [r for r in csv.DictReader(l for l in open("docs/results/bench.csv") if not l.startswith("#"))]
agg = defaultdict(lambda: defaultdict(list))
for r in rows:
    for k in ("throughput_meals_per_s", "mean_wait_ms", "max_wait_ms"):
        agg[(r["policy"], int(r["philosophers"]))][k].append(float(r[k]))
mean = lambda v: sum(v) / len(v)

def grouped(ax, key, title, unit, reduce=mean):
    w = 0.36
    for j, (n, col) in enumerate(((5, BLUE), (10, ORANGE))):
        vals = [reduce(agg[(p, n)][key]) for p in POL]
        xs = [i + (j - 0.5) * (w + 0.03) for i in range(len(POL))]
        ax.bar(xs, vals, w, color=col, label=f"N = {n}", zorder=3)
        for x, v in zip(xs, vals):
            ax.text(x, v, f"{v:.0f}", ha="center", va="bottom", fontsize=7, color=MUTED)
    ax.set_xticks(range(len(POL)), [LABEL[p] for p in POL], fontsize=8)
    ax.set_ylabel(unit)
    ax.set_title(title, loc="left", fontsize=10, fontweight="bold", color=INK)
    ax.grid(axis="y", color=GRID, zorder=0)
    ax.legend(frameon=False, fontsize=8, loc="upper right")

fig, ax = plt.subplots(figsize=(6.6, 2.7), dpi=220)
grouped(ax, "throughput_meals_per_s", "Throughput by policy (higher is better)", "meals / second")
fig.tight_layout(); fig.savefig(os.path.join(out, "fig_throughput.png")); plt.close(fig)

fig, axs = plt.subplots(1, 2, figsize=(6.6, 2.6), dpi=220)
grouped(axs[0], "mean_wait_ms", "Mean wait (lower is better)", "ms")
grouped(axs[1], "max_wait_ms", "Worst-case wait (lower is better)", "ms", reduce=max)
for a in axs: a.tick_params(axis="x", labelsize=6.5)
fig.tight_layout(); fig.savefig(os.path.join(out, "fig_wait.png")); plt.close(fig)

if os.path.exists("docs/results/bypass_sweep.csv"):
    sw = defaultdict(lambda: defaultdict(list))
    for r in csv.DictReader(open("docs/results/bypass_sweep.csv")):
        sw[int(r["k"])]["t"].append(float(r["throughput"])); sw[int(r["k"])]["m"].append(float(r["max_wait_ms"]))
    ks = sorted(sw); lab = [str(k) for k in ks]
    fig, axs = plt.subplots(1, 2, figsize=(6.6, 2.4), dpi=220)
    axs[0].plot(lab, [mean(sw[k]["t"]) for k in ks], color=BLUE, lw=2, marker="o", ms=5, zorder=3)
    axs[0].set_title("Throughput vs bypass limit K", loc="left", fontsize=10, fontweight="bold")
    axs[0].set_ylabel("meals / second")
    axs[1].plot(lab, [max(sw[k]["m"]) for k in ks], color=ORANGE, lw=2, marker="o", ms=5, zorder=3)
    axs[1].set_title("Worst-case wait vs bypass limit K", loc="left", fontsize=10, fontweight="bold")
    axs[1].set_ylabel("ms")
    for a in axs:
        a.set_xlabel("K  (0 = strict FIFO)"); a.grid(axis="y", color=GRID, zorder=0)
    fig.tight_layout(); fig.savefig(os.path.join(out, "fig_bypass_sweep.png")); plt.close(fig)

if os.path.exists("docs/results/deadlock_gap.csv"):
    g = list(csv.DictReader(open("docs/results/deadlock_gap.csv")))
    fig, ax = plt.subplots(figsize=(3.3, 2.4), dpi=220)
    xs = [r["gap_ms"] for r in g]; ys = [100 * int(r["deadlocked"]) / int(r["trials"]) for r in g]
    ax.bar(xs, ys, 0.6, color=BLUE, zorder=3)
    for x, y in zip(xs, ys): ax.text(x, y, f"{y:.0f}%", ha="center", va="bottom", fontsize=7, color=MUTED)
    ax.set_ylim(0, 110); ax.set_xlabel("gap between first and second pickup (ms)")
    ax.set_ylabel("runs deadlocked (%)"); ax.grid(axis="y", color=GRID, zorder=0)
    ax.set_title("Naive algorithm: deadlock rate", loc="left", fontsize=10, fontweight="bold")
    fig.tight_layout(); fig.savefig(os.path.join(out, "fig_deadlock_gap.png")); plt.close(fig)
print("figures written to", out)
