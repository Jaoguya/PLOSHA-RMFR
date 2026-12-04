"""Four-panel figures for the FinalOverleaf experiments (Exp1-Exp6).

Reads the summary CSVs written by
    ./plosha_rmfr --experiment paperN [--runs R] [--epochs E]
(default output root: schemes/plosha_rmfr/) and writes figures/ExpN.pdf.

Every point is a run-level mean; error bars are 95% confidence intervals
(the *_ci95 columns). Panels whose input is missing are drawn empty with a
note instead of failing, so partial reruns still produce figures.

Usage:  python plots/generate_paper_plots.py [--results DIR] [--out DIR]
"""
import argparse
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
plt.rcParams.update({"font.family": "serif", "font.size": 10, "axes.labelsize": 10,
                     "legend.fontsize": 8, "legend.framealpha": 0.9})

STYLE = {
    "flat_epoch": ("Flat-Epoch", "#7f7f7f", "x"),
    "fixed_slot": ("Fixed-Slot", "#ff7f0e", "s"),
    "adaptive_slot": ("Adaptive-Slot", "#2ca02c", "^"),
    "fixed_dmc": ("Fixed-DMC", "#9467bd", "v"),
    "full_plosha": ("PLOSHA (full)", "#1f77b4", "o"),
    "full_plosha_rmfr": ("PLOSHA-RMFR", "#1f77b4", "o"),
    "full_rmfr": ("PLOSHA-RMFR", "#1f77b4", "o"),
    "rmfr_nodmc": ("RMFR w/o DMC", "#d62728", "D"),
    "plosha_rmfr": ("PLOSHA-RMFR", "#1f77b4", "o"),
    "reactive": ("Reactive", "#ff7f0e", "s"),
    "norisk": ("NoRisk", "#2ca02c", "^"),
}


def style(name):
    base = name.replace("_retx", "").replace("_noretx", "")
    label, color, marker = STYLE.get(base, (base, None, "o"))
    if name.endswith("_noretx"):
        label += " (no retx)"
    return label, color, marker, ("--" if name.endswith("_noretx") else "-")


def load(path):
    path = Path(path)
    if not path.exists():
        print(f"  [missing] {path}")
        return None
    return pd.read_csv(path)


def axes_style(ax, title, xlabel, ylabel):
    ax.set_title(title, fontsize=10, loc="left")
    ax.set_xlabel(xlabel)
    ax.set_ylabel(ylabel)
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)
    ax.grid(True, linestyle="--", alpha=0.5, color="#d3d3d3")


def empty(ax, title):
    ax.set_title(title, fontsize=10, loc="left")
    ax.text(0.5, 0.5, "no data", ha="center", va="center", transform=ax.transAxes, color="gray")
    ax.set_xticks([])
    ax.set_yticks([])


def lines(ax, df, x, metric, group="variant", only=None, title="", xlabel="", ylabel=""):
    if df is None or f"{metric}_mean" not in df.columns:
        return empty(ax, title)
    for g, d in df.groupby(group, sort=False):
        if only and not only(g):
            continue
        d = d.sort_values(x)
        label, color, marker, ls = style(str(g))
        ax.errorbar(d[x], d[f"{metric}_mean"], yerr=d.get(f"{metric}_ci95"), label=label,
                    color=color, marker=marker, linestyle=ls, markersize=4, capsize=2, linewidth=1.2)
    axes_style(ax, title, xlabel, ylabel)
    ax.legend()


def bars(ax, df, cat, metric, group="variant", title="", xlabel="", ylabel=""):
    if df is None or f"{metric}_mean" not in df.columns:
        return empty(ax, title)
    cats = sorted(df[cat].unique())
    groups = list(dict.fromkeys(df[group]))
    w = 0.8 / max(1, len(groups))
    xs = np.arange(len(cats))
    for gi, g in enumerate(groups):
        d = df[df[group] == g].set_index(cat).reindex(cats)
        label, color, _, _ = style(str(g))
        ax.bar(xs + (gi - (len(groups) - 1) / 2) * w, d[f"{metric}_mean"], w,
               yerr=d.get(f"{metric}_ci95"), label=label, color=color, capsize=2)
    ax.set_xticks(xs)
    ax.set_xticklabels([f"{c:g}" if isinstance(c, (int, float, np.floating)) else str(c) for c in cats])
    axes_style(ax, title, xlabel, ylabel)
    ax.legend()


def save(fig, out, name):
    out.mkdir(parents=True, exist_ok=True)
    fig.tight_layout()
    fig.savefig(out / f"{name}.pdf", bbox_inches="tight")
    fig.savefig(out / f"{name}.png", dpi=200, bbox_inches="tight")
    plt.close(fig)
    print(f"  wrote {out / name}.pdf")


def exp1(res, out):
    d = res / "paper_exp1_ablation"
    a, b = load(d / "summary_failure_free.csv"), load(d / "summary_crash.csv")
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    lines(ax[0, 0], a, "num_sensors", "agg_latency_ms", title="(a) Aggregation latency",
          xlabel="Number of sensors", ylabel="Latency per domain-epoch (ms)")
    lines(ax[0, 1], a, "num_sensors", "checkpoint_overhead_ms", title="(b) Checkpoint overhead",
          xlabel="Number of sensors", ylabel="Checkpoint cost (ms)")
    bars(ax[1, 0], b, "crash_time", "g_reuse", title="(c) Preserved-work ratio $G_{reuse}$",
         xlabel="Crash time (fraction of epoch)", ylabel="$N_{cp}/N_{due}$")
    bars(ax[1, 1], b, "crash_time", "n_rec", title="(d) Reports to reconstruct $N_{rec}$",
         xlabel="Crash time (fraction of epoch)", ylabel="Reports")
    save(fig, out, "Exp1")


def exp2(res, out):
    d = res / "exp2_scheduling_efficiency"
    s, t = load(d / "summary.csv"), load(d / "trajectory.csv")
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    lines(ax[0, 0], s, "num_fog_nodes", "workload_imbalance", title="(a) Workload imbalance $I_W$",
          xlabel="Number of fog nodes", ylabel="$I_W$")
    lines(ax[0, 1], s, "num_fog_nodes", "deadline_miss_ratio", title="(b) Deadline-miss ratio",
          xlabel="Number of fog nodes", ylabel="Share of reports")
    lines(ax[1, 0], s, "num_fog_nodes", "migrations_per_epoch", title="(c) Migrations per epoch",
          xlabel="Number of fog nodes", ylabel="Sensor re-associations")
    if t is not None:
        nmax = t["num_fog_nodes"].max()
        lines(ax[1, 1], t[t["num_fog_nodes"] == nmax], "epoch", "workload_imbalance",
              title=f"(d) $I_W$ trajectory ({int(nmax)} nodes)", xlabel="Epoch", ylabel="$I_W$")
        for e, txt in ((12, "burst"), (21, "degradation")):
            ax[1, 1].axvline(e, color="gray", linestyle=":", linewidth=1)
            ax[1, 1].text(e + 0.3, ax[1, 1].get_ylim()[1] * 0.95, txt, fontsize=7, color="gray", va="top")
    else:
        empty(ax[1, 1], "(d) $I_W$ trajectory")
    save(fig, out, "Exp2")


def exp3(res, out):
    d = res / "paper_exp3_fault_recovery"
    a, b = load(d / "summary_failure_ratio.csv"), load(d / "summary_crash_timing.csv")
    retx = lambda g: g.endswith("_retx")  # noqa: E731
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    lines(ax[0, 0], a, "failure_ratio", "rec_total_ms", only=retx, title="(a) End-to-end recovery latency",
          xlabel="Failed-node ratio", ylabel="Crash to reconstruction (ms)")
    lines(ax[0, 1], a, "failure_ratio", "n_rec", only=retx, title="(b) Reports to reconstruct",
          xlabel="Failed-node ratio", ylabel="$N_{rec}$ per crashed domain")
    lines(ax[1, 0], a, "failure_ratio", "v_rec_crashed", title="(c) Completeness of crashed domains",
          xlabel="Failed-node ratio", ylabel="$V_{rec}$")
    ax3 = ax[1, 1]
    if b is not None and "rec_detect_ms_mean" in b.columns:
        sub = b[b["variant"].str.endswith("_retx") & (b["crash_time"] == 0.5)]
        parts = [("rec_detect_ms", "detection"), ("rec_owner_key_ms", "ownership+keys"),
                 ("rec_restore_ms", "checkpoint restore"), ("rec_reconstruct_ms", "reconstruction")]
        bottom = np.zeros(len(sub))
        names = [style(v)[0] for v in sub["variant"]]
        for col, lab in parts:
            vals = sub[f"{col}_mean"].fillna(0).to_numpy()
            ax3.bar(names, vals, bottom=bottom, label=lab)
            bottom += vals
        axes_style(ax3, "(d) Recovery latency breakdown (crash at 50%)", "", "ms")
        ax3.legend()
        ax3.tick_params(axis="x", labelrotation=15)
    else:
        empty(ax3, "(d) Recovery latency breakdown")
    save(fig, out, "Exp3")


def exp4(res, out):
    d = res / "paper_exp4_granularity"
    c, s = load(d / "summary_cost_curve.csv"), load(d / "summary_selection.csv")
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    if c is not None:
        for cond, g in c.groupby("condition", sort=False):
            g = g.sort_values("m")
            ax[0, 0].errorbar(g["m"], g["J_obs_mean"], yerr=g["J_obs_ci95"], marker="o", markersize=3,
                              capsize=2, label=cond.replace("_", " "))
            ax[0, 1].plot(g["m"], g["J_pred"], marker=".", label=cond.replace("_", " "))
        for a_ in (ax[0, 0], ax[0, 1]):
            a_.axvspan(16.5, 20.5, color="#eeeeee", zorder=0)
        axes_style(ax[0, 0], "(a) Measured cost $J_{obs}(m)$", "Micro-slots $m$", "ms")
        axes_style(ax[0, 1], "(b) Predicted cost $J(m)=am+b/m$", "Micro-slots $m$", "ms")
        ax[0, 0].legend(); ax[0, 1].legend()
        comb = c[c["condition"] == c["condition"].iloc[-1]].sort_values("m")
        ax[1, 1].errorbar(comb["m"], comb["C_cp_ms_mean"], yerr=comb["C_cp_ms_ci95"], marker="s",
                          markersize=3, capsize=2, label="$C_{cp}$")
        ax[1, 1].errorbar(comb["m"], comb["C_rec_ms_mean"], yerr=comb["C_rec_ms_ci95"], marker="^",
                          markersize=3, capsize=2, label="$C_{rec}$")
        axes_style(ax[1, 1], f"(d) Trade-off ({comb['condition'].iloc[0].replace('_', ' ')})",
                   "Micro-slots $m$", "ms")
        ax[1, 1].legend()
    else:
        for a_ in (ax[0, 0], ax[0, 1], ax[1, 1]):
            empty(a_, "")
    if s is not None:
        cols = [("gap_adaptive", "Adaptive"), ("gap_risk_only", "Risk-Only"), ("gap_fixed_1", "m=1"),
                ("gap_fixed_4", "m=4"), ("gap_fixed_8", "m=8"), ("gap_fixed_16", "m=16")]
        xs = np.arange(len(s))
        w = 0.8 / len(cols)
        for k, (col, lab) in enumerate(cols):
            ax[1, 0].bar(xs + (k - (len(cols) - 1) / 2) * w, 100 * s[col], w, label=lab)
        ax[1, 0].set_xticks(xs)
        ax[1, 0].set_xticklabels([x.replace("_", "\n") for x in s["condition"]], fontsize=7)
        axes_style(ax[1, 0], "(c) Optimality gap vs. empirical oracle", "", "Gap (%)")
        ax[1, 0].legend(ncol=2)
    else:
        empty(ax[1, 0], "(c) Optimality gap")
    save(fig, out, "Exp4")


def exp5(res, out):
    d = res / "paper_exp5_communication"
    a, b = load(d / "summary_sensor_sweep.csv"), load(d / "summary_failure_ratio.csv")
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    if a is not None:
        a = a.copy()
        for col in ("b_total_per_domain_epoch", "storage_per_domain_epoch"):
            a[f"{col}_mean"] /= 1024.0
            a[f"{col}_ci95"] /= 1024.0
    lines(ax[0, 0], a, "num_sensors", "b_total_per_domain_epoch", title="(a) Total communication",
          xlabel="Number of sensors", ylabel="KB per domain-epoch")
    if a is not None:
        top = a[a["num_sensors"] == a["num_sensors"].max()]
        names = [style(v)[0] for v in top["variant"]]
        bottom = np.zeros(len(top))
        for col, lab in (("b_data", "$B_{data}$"), ("b_coord", "$B_{coord}$"), ("b_rec", "$B_{rec}$")):
            vals = top[f"{col}_per_domain_epoch_mean"].to_numpy() / 1024.0
            ax[0, 1].bar(names, vals, bottom=bottom, label=lab)
            bottom += vals
        axes_style(ax[0, 1], f"(b) Decomposition ({int(top['num_sensors'].iloc[0])} sensors)", "",
                   "KB per domain-epoch")
        ax[0, 1].legend()
    else:
        empty(ax[0, 1], "(b) Decomposition")
    lines(ax[1, 0], a, "num_sensors", "registration_latency_ms", title="(c) Checkpoint registration latency",
          xlabel="Number of sensors", ylabel="ms")
    if b is not None:
        b = b.copy()
        b["crash_epoch_b_rec_total_mean"] /= 1024.0
        b["crash_epoch_b_rec_total_ci95"] /= 1024.0
    lines(ax[1, 1], b, "failure_ratio", "crash_epoch_b_rec_total", title="(d) Recovery traffic",
          xlabel="Failed-node ratio", ylabel="KB in the crash epoch")
    save(fig, out, "Exp5")


def exp6(res, out):
    d = res / "paper_exp6_availability"
    s = load(d / "summary.csv")
    fig, ax = plt.subplots(2, 2, figsize=(10, 7.5))
    lines(ax[0, 0], s, "failure_ratio", "v_rec_crash_epoch", title="(a) Completeness $V_{rec}$ (crash epoch)",
          xlabel="Failed-node ratio", ylabel="$V_{rec}$")
    lines(ax[0, 1], s, "failure_ratio", "A_complete", title="(b) Complete availability $A_{complete}$",
          xlabel="Failed-node ratio", ylabel="Share of domain-epochs")
    if s is not None:
        full = s[s["variant"] == s["variant"].iloc[0]].sort_values("failure_ratio")
        for tau, mk in (("0.9", "o"), ("0.95", "s"), ("1", "^")):
            col = f"A_service_{tau}"
            if f"{col}_mean" in full.columns:
                ax[1, 0].errorbar(full["failure_ratio"], full[f"{col}_mean"], yerr=full[f"{col}_ci95"],
                                  marker=mk, markersize=4, capsize=2, label=rf"$\tau_{{app}}$={tau}")
        axes_style(ax[1, 0], f"(c) Service availability ({style(full['variant'].iloc[0])[0]})",
                   "Failed-node ratio", "$A_{service}$")
        ax[1, 0].legend()
    else:
        empty(ax[1, 0], "(c) Service availability")
    lines(ax[1, 1], s, "failure_ratio", "e_sum_max", title="(d) Aggregation error $E_{sum}$ (max)",
          xlabel="Failed-node ratio", ylabel="|Dec(C) - sum|")
    save(fig, out, "Exp6")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--results", default=str(ROOT / "schemes" / "plosha_rmfr"))
    p.add_argument("--out", default=str(ROOT / "figures"))
    a = p.parse_args()
    res, out = Path(a.results), Path(a.out)
    for f in (exp1, exp2, exp3, exp4, exp5, exp6):
        print(f"[{f.__name__}]")
        f(res, out)


if __name__ == "__main__":
    main()
