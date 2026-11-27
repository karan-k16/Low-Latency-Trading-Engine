"""Backtest the C++ inventory market maker and a pure-Python strategy side by side.

    python python/examples/backtest_market_maker.py                      # synthetic session
    python python/examples/backtest_market_maker.py data/01302019.itch --symbol AAPL --plot mm.png
"""

import argparse
import time

import lle
from lle.plotting import fill_stats, plot_backtest


class JoinTheTouch(lle.Strategy):
    """Quote one lot at the best bid and offer; stop adding to a side once
    inventory hits the limit. Written in Python to show the strategy API."""

    def __init__(self, size=100, max_inventory=500):
        super().__init__()
        self.size = size
        self.max_inventory = max_inventory
        self.quotes = {lle.Buy: (0, 0.0), lle.Sell: (0, 0.0)}  # side -> (order id, price)

    def on_book_update(self, ctx, bbo):
        if not bbo.two_sided or ctx.killed:
            return
        pos = ctx.position
        self._work(ctx, lle.Buy, bbo.bid_price if pos < self.max_inventory else None)
        self._work(ctx, lle.Sell, bbo.ask_price if pos > -self.max_inventory else None)

    def _work(self, ctx, side, price):
        oid, cur = self.quotes[side]
        if oid and cur == price:
            return
        if oid:
            ctx.cancel_order(oid)
        self.quotes[side] = (0, 0.0)
        if price is not None:
            new_id = ctx.send_order(side, price, self.size)
            if new_id:
                self.quotes[side] = (new_id, price)

    def on_fill(self, ctx, fill):
        if fill.leaves == 0:
            for side, (oid, _) in self.quotes.items():
                if oid == fill.order_id:
                    self.quotes[side] = (0, 0.0)

    def on_order_update(self, ctx, update):
        if update.status in (lle.OrderStatus.Cancelled, lle.OrderStatus.Rejected):
            for side, (oid, _) in self.quotes.items():
                if oid == update.order_id:
                    self.quotes[side] = (0, 0.0)

    def on_end(self, ctx):
        ctx.cancel_all()


def run(data, symbol, strategy, label):
    cfg = lle.BacktestConfig(symbol=symbol, timer_interval_ns=1_000_000)
    cfg.latency = lle.LatencyModel(md_latency_ns=2_000, order_latency_ns=3_000, ack_latency_ns=3_000)
    cfg.risk = lle.RiskLimits(max_position=2_000, max_loss=5_000)
    t0 = time.perf_counter()
    bt = lle.Backtester(cfg, strategy)
    r = bt.run_bytes(data) if isinstance(data, bytes) else bt.run_file(data)
    print(f"--- {label} ({time.perf_counter() - t0:.2f}s)")
    print(r.summary())
    print(fill_stats(r))
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("path", nargs="?", help="raw ITCH file; omit for a synthetic session")
    ap.add_argument("--symbol", default="AAPL")
    ap.add_argument("--plot", help="write a PNG of the C++ market maker run")
    args = ap.parse_args()

    data = args.path or lle.generate_itch_bytes(messages=2_000_000, symbols=8, rate=200_000)

    params = lle.MarketMakerParams(quote_size=100, half_spread_ticks=1, skew_ticks=0.5, max_inventory=500)
    cpp = run(data, args.symbol, lle.InventoryMarketMaker(params), "C++ InventoryMarketMaker")
    run(data, args.symbol, JoinTheTouch(), "Python JoinTheTouch")

    if args.plot:
        plot_backtest(cpp, path=args.plot)
        print("wrote", args.plot)


if __name__ == "__main__":
    main()
