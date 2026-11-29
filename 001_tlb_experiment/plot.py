"""plot.py — turns results/main.csv (and results/sweep.csv if present) into 1920x1080 charts for the video.

    pip install matplotlib
    python3 plot.py
"""
import csv, statistics, os
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

BG, FG, DIM = "#0b1220", "#e8eefc", "#8a97b4"
C4K, CHUGE = "#7c5cff", "#22d3ee"
OUT = "results"

plt.rcParams.update({"font.size": 22, "text.color": FG, "axes.labelcolor": FG, "xtick.color": DIM,
                     "ytick.color": DIM, "axes.edgecolor": DIM, "figure.facecolor": BG, "axes.facecolor": BG})

def med(rows, pages, mode):
    return statistics.median(float(r["ns_per_access"]) for r in rows if r["pages"] == pages and r["mode"] == mode)

rows = list(csv.DictReader(open(f"{OUT}/main.csv")))
fig, ax = plt.subplots(figsize=(19.2, 10.8), dpi=100)
labels = ["Random access", "Sequential access"]
a = [med(rows, "4k", "random"), med(rows, "4k", "seq")]
b = [med(rows, "thp", "random"), med(rows, "thp", "seq")]
x = [0, 1]; w = 0.36
bars1 = ax.bar([i - w / 2 for i in x], a, w, color=C4K, label="4 KB pages")
bars2 = ax.bar([i + w / 2 for i in x], b, w, color=CHUGE, label="2 MB large pages")
for bars in (bars1, bars2):
    for bar in bars:
        ax.text(bar.get_x() + bar.get_width() / 2, bar.get_height(), f"{bar.get_height():.1f} ns",
                ha="center", va="bottom", fontsize=24, color=FG)
for i in x:
    ax.text(i, max(max(a[i], b[i]) * 1.18, max(a + b) * 0.10), f"{a[i] / b[i]:.2f}x", ha="center", fontsize=34, color=FG, weight="bold")
ax.set_xticks(x); ax.set_xticklabels(labels, fontsize=26)
ax.set_ylabel("Time per memory access (ns, lower is better)")
ax.set_ylim(0, max(a + b) * 1.35)
size = rows[0]["size_mb"]
ax.set_title(f"Same code, same {size} MB array: only the page size changes", fontsize=30, pad=24)
ax.legend(frameon=False, fontsize=24, loc="upper right")
for s in ("top", "right"): ax.spines[s].set_visible(False)
plt.tight_layout(); plt.savefig(f"{OUT}/chart_main.png"); print(f"wrote {OUT}/chart_main.png")

if os.path.exists(f"{OUT}/sweep.csv"):
    sw = list(csv.DictReader(open(f"{OUT}/sweep.csv")))
    sizes = sorted({int(r["size_mb"]) for r in sw})
    get = lambda p: [float(next(r["ns_per_access"] for r in sw if int(r["size_mb"]) == s and r["pages"] == p)) for s in sizes]
    fig, ax = plt.subplots(figsize=(19.2, 10.8), dpi=100)
    ax.plot(sizes, get("4k"), "-o", color=C4K, lw=4, ms=10, label="4 KB pages")
    ax.plot(sizes, get("thp"), "-o", color=CHUGE, lw=4, ms=10, label="2 MB large pages")
    ax.set_xscale("log", base=2)
    ax.set_xticks(sizes); ax.set_xticklabels([f"{s} MB" if s < 1024 else f"{s // 1024} GB" for s in sizes], rotation=0, fontsize=18)
    ax.set_xlabel("Array size (random access)"); ax.set_ylabel("ns per access (lower is better)")
    ax.set_title("Random access as the array grows: 4 KB vs 2 MB pages", fontsize=30, pad=24)
    ax.legend(frameon=False, fontsize=24)
    for s in ("top", "right"): ax.spines[s].set_visible(False)
    plt.tight_layout(); plt.savefig(f"{OUT}/chart_sweep.png"); print(f"wrote {OUT}/chart_sweep.png")
