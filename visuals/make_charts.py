"""Draw the charts for the video from real rr_sim output.

Needs Python 3 and matplotlib. Record the data first, in the project folder:
    for q in 20 100 500; do
        taskset -c 0 ./rr_sim --quantum=$q > visuals/data/q$q.txt
    done
Then run:
    python3 visuals/make_charts.py
"""
import re
from pathlib import Path

import matplotlib
matplotlib.use("Agg")  # write files, no window
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.patches import Patch, PathPatch
from matplotlib.path import Path as Shape

FOLDER = Path(__file__).parent
QUANTA = [20, 100, 500]
PROCESSES = ["compile", "encode", "filecopy", "editor"]
COLORS = {"compile": "#257de0", "encode": "#f47230",
          "filecopy": "#00b894", "editor": "#f2a600"}
READY_COLOR = "#d4d4d4"
INK, MUTED, GRID = "#191919", "#666666", "#e4e4e4"

LOG_LINE = re.compile(r"\[\s*(\d+) ms\] (\S+)\s+(\S+)")


def read_run(quantum):
    """Return the RUNNING and READY periods, and the two summary numbers."""
    text = (FOLDER / "data" / f"q{quantum}.txt").read_text()
    running = {p: [] for p in PROCESSES}
    ready = {p: [] for p in PROCESSES}
    since = {}
    for time, event, name in LOG_LINE.findall(text):
        time = int(time)
        if event == "DISPATCH":
            ready[name].append((since[name], time))
        elif event in ("PREEMPT", "BLOCK", "EXIT"):
            running[name].append((since[name], time))
        since[name] = time
    return {
        "quantum": quantum,
        "running": running,
        "ready": ready,
        "end": max(since.values()),
        "switches": int(re.search(r"Context switches:\s+(\d+)", text)[1]),
        "delay": int(re.search(r"^editor(?:\s+\d+){3}\s+(\d+)", text, re.M)[1]),
    }


def draw_lanes(ax, run, end):
    """One row per process: colour = has the CPU, thin gray = wants the CPU."""
    for row, name in enumerate(PROCESSES):
        for start, stop in run["ready"][name]:
            ax.barh(row, stop - start, left=start, height=0.12,
                    color=READY_COLOR, linewidth=0)
        for start, stop in run["running"][name]:
            ax.barh(row, stop - start, left=start, height=0.56,
                    color=COLORS[name], linewidth=0, zorder=3,
                    snap=False)  # else the thin editor bars lose their colour
    ax.set_yticks(range(len(PROCESSES)), PROCESSES)
    ax.set_ylim(len(PROCESSES) - 0.4, -0.6)
    ax.set_xlim(0, end)
    ax.grid(axis="x", color=GRID, linewidth=1)
    ax.set_axisbelow(True)
    ax.tick_params(length=0, colors=MUTED)
    ax.tick_params(axis="y", labelcolor=INK)
    for side in ax.spines.values():
        side.set_visible(False)


def new_figure(title, subtitle):
    fig = plt.figure(figsize=(16, 9), dpi=120, facecolor="white")
    fig.text(0.05, 0.925, title, fontsize=30, fontweight="bold", color=INK)
    fig.text(0.05, 0.875, subtitle, fontsize=18, color=MUTED)
    return fig


def add_legend(fig):
    handles = [Patch(color=COLORS[p], label=f"{p} has the CPU") for p in PROCESSES]
    handles.append(Patch(color=READY_COLOR, label="ready, waits for the CPU"))
    fig.legend(handles=handles, loc="lower left", bbox_to_anchor=(0.043, 0.012),
               ncols=5, frameon=False, fontsize=15, labelcolor=INK,
               handlelength=1, handleheight=1, columnspacing=1.6)


def save(fig, name):
    fig.savefig(FOLDER / name)
    plt.close(fig)
    print("wrote", FOLDER / name)


def chart_first_second(run):
    fig = new_figure("One CPU, four processes: the first second",
                     f"Time slice {run['quantum']} ms. "
                     "A row with no bar means: not arrived yet, or waiting for I/O.")
    ax = fig.add_axes((0.12, 0.17, 0.83, 0.64))
    draw_lanes(ax, run, 1000)
    ax.set_xlabel("Time (ms)", color=MUTED)

    # The first time that filecopy is ready again after its I/O
    start, stop = run["ready"]["filecopy"][1]
    row = PROCESSES.index("filecopy")
    ax.annotate(f"Wake-up delay: {stop - start} ms",
                xy=((start + stop) / 2, row + 0.08), xytext=(start - 60, row + 0.72),
                fontsize=17, color=INK, ha="center", va="center",
                arrowprops={"arrowstyle": "-", "color": MUTED, "linewidth": 1.5})
    add_legend(fig)
    save(fig, "1_first_second.png")


def chart_full_run(run):
    fig = new_figure("The full run",
                     f"Time slice {run['quantum']} ms, {run['switches']} context "
                     f"switches, {run['end'] / 1000:.1f} seconds.")
    ax = fig.add_axes((0.12, 0.17, 0.83, 0.64))
    draw_lanes(ax, run, run["end"])
    ax.set_xlabel("Time (ms)", color=MUTED)
    add_legend(fig)
    save(fig, "2_full_run.png")


def chart_compare_gantt(runs):
    fig = new_figure("A longer time slice means longer turns",
                     "The first 2 seconds of the same work, with three time slices.")
    for i, run in enumerate(runs):
        ax = fig.add_axes((0.12, 0.65 - i * 0.255, 0.83, 0.175))
        draw_lanes(ax, run, 2000)
        ax.tick_params(axis="y", labelsize=14)
        ax.set_title(f"Time slice {run['quantum']} ms", loc="left",
                     fontsize=17, fontweight="bold", color=INK, pad=6)
        if i < len(runs) - 1:
            ax.tick_params(axis="x", labelbottom=False)
    ax.set_xlabel("Time (ms)", color=MUTED, fontsize=14, labelpad=1)
    ax.tick_params(axis="x", labelsize=14)
    add_legend(fig)
    save(fig, "3_compare_time_slices.png")


def draw_column(ax, x, height, top, color):
    """A column with a square base and rounded top corners."""
    w, rx, ry = 0.17, 0.03, top * 0.014
    points = [(x - w, 0), (x - w, height - ry), (x - w, height), (x - w + rx, height),
              (x + w - rx, height), (x + w, height), (x + w, height - ry), (x + w, 0),
              (x - w, 0)]
    codes = [Shape.MOVETO, Shape.LINETO, Shape.CURVE3, Shape.CURVE3, Shape.LINETO,
             Shape.CURVE3, Shape.CURVE3, Shape.LINETO, Shape.CLOSEPOLY]
    ax.add_patch(PathPatch(Shape(points, codes), color=color, linewidth=0))


def draw_columns(fig, left, runs, key, unit, title, color):
    ax = fig.add_axes((left, 0.13, 0.4, 0.58))
    top = max(run[key] for run in runs) * 1.15
    for x, run in enumerate(runs):
        draw_column(ax, x, run[key], top, color)
        ax.text(x, run[key] + top * 0.015, f"{run[key]}{unit}", ha="center",
                va="bottom", fontsize=22, fontweight="bold", color=INK)
    ax.set_title(title, loc="left", fontsize=20, fontweight="bold", color=INK, pad=14)
    ax.set_xlim(-0.6, len(runs) - 0.4)
    ax.set_ylim(0, top)
    ax.set_xticks(range(len(runs)), [f"{run['quantum']} ms" for run in runs])
    ax.set_xlabel("Time slice", color=MUTED)
    ax.set_yticks([])  # every column shows its value
    ax.tick_params(length=0, labelcolor=INK)
    for name, side in ax.spines.items():
        side.set_visible(name == "bottom")
        side.set_color(GRID)


def chart_trade_off(runs):
    fig = new_figure("The trade-off: fast response or few switches",
                     "A longer time slice saves context switches, "
                     "but the editor waits longer for the CPU.")
    draw_columns(fig, 0.05, runs, "delay", " ms",
                 "Average wake-up delay of the editor", COLORS["editor"])
    draw_columns(fig, 0.55, runs, "switches", "",
                 "Context switches in one run", COLORS["compile"])
    save(fig, "4_trade_off.png")


def main():
    installed = {font.name for font in font_manager.fontManager.ttflist}
    for font in ("Segoe UI", "Ubuntu", "DejaVu Sans"):
        if font in installed:
            plt.rcParams["font.family"] = font
            break
    plt.rcParams["font.size"] = 17

    runs = [read_run(quantum) for quantum in QUANTA]
    middle = runs[1]
    chart_first_second(middle)
    chart_full_run(middle)
    chart_compare_gantt(runs)
    chart_trade_off(runs)


if __name__ == "__main__":
    main()
