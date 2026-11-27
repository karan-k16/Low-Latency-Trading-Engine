"""Matplotlib helpers for backtest results (``pip install lle[plot]``)."""

import numpy as np


def plot_backtest(result, title=None, path=None):
    import matplotlib.pyplot as plt

    s = result.samples
    f = result.fills
    t = (s["ts"] - s["ts"][0]) / 1e9 if len(s["ts"]) else s["ts"]

    fig, axes = plt.subplots(3, 1, figsize=(11, 8), sharex=True)
    ax = axes[0]
    ax.plot(t, s["mid"], lw=0.8, color="0.3", label="mid")
    if len(f["ts"]):
        ft = (f["ts"] - s["ts"][0]) / 1e9
        buys = f["side"] > 0
        ax.scatter(ft[buys], f["price"][buys], s=8, color="tab:green", label="buy fill", zorder=3)
        ax.scatter(ft[~buys], f["price"][~buys], s=8, color="tab:red", label="sell fill", zorder=3)
    ax.set_ylabel("price ($)")
    ax.legend(loc="upper left", fontsize=8)

    axes[1].step(t, s["position"], where="post", color="tab:blue")
    axes[1].axhline(0, color="0.7", lw=0.5)
    axes[1].set_ylabel("position (sh)")

    axes[2].plot(t, s["pnl"], color="tab:purple")
    axes[2].axhline(0, color="0.7", lw=0.5)
    axes[2].set_ylabel("P&L ($)")
    axes[2].set_xlabel("seconds since first sample")

    fig.suptitle(
        title or rf"P&L \${result.pnl:,.2f}   fills {result.num_fills}   max drawdown \${result.max_drawdown:,.2f}"
    )
    fig.tight_layout()
    if path:
        fig.savefig(path, dpi=120)
    return fig


def fill_stats(result):
    """Simple per-fill statistics as a dict."""
    f = result.fills
    n = len(f["ts"])
    if n == 0:
        return {"fills": 0}
    return {
        "fills": n,
        "maker_ratio": float(np.mean(f["maker"])),
        "avg_fill_size": float(np.mean(f["qty"])),
        "buy_volume": int(f["qty"][f["side"] > 0].sum()),
        "sell_volume": int(f["qty"][f["side"] < 0].sum()),
        "max_abs_position": int(np.max(np.abs(f["position"]))),
    }
