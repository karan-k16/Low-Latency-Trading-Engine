import numpy as np
import pytest

import lle


@pytest.fixture(scope="module")
def session_bytes():
    return lle.generate_itch_bytes(messages=200_000, symbols=4, seed=7)


def test_replay_builds_books(session_bytes):
    bm = lle.BookManager(expected_orders=1 << 16)
    stats = bm.process_bytes(session_bytes)
    assert stats["messages"] > 200_000
    assert stats["unknown_types"] == 0
    assert bm.stats()["unknown_order"] == 0
    assert bm.check_invariants()
    assert set(bm.symbols()) == {"AAPL", "MSFT", "NVDA", "AMZN"}

    book = bm.book_by_symbol("AAPL")
    assert book.symbol == "AAPL" and book.locate == 1
    bbo = book.bbo()
    assert bbo.two_sided and bbo.bid_price < bbo.ask_price
    assert bbo.mid == pytest.approx((bbo.bid_price + bbo.ask_price) / 2)
    bids = book.depth(lle.Buy, 5)
    asks = book.depth(lle.Sell, 5)
    assert bids[0][0] == pytest.approx(bbo.bid_price)
    assert all(bids[i][0] > bids[i + 1][0] for i in range(len(bids) - 1))
    assert all(asks[i][0] < asks[i + 1][0] for i in range(len(asks) - 1))
    assert book.qty_at(lle.Buy, bbo.bid_price) == bbo.bid_qty

    with pytest.raises(KeyError):
        bm.book_by_symbol("NOPE")


def test_incremental_replay_matches_full_replay(session_bytes):
    full = lle.BookManager(expected_orders=1 << 16)
    total = full.process_bytes(session_bytes)["messages"]

    bm = lle.BookManager(expected_orders=1 << 16)
    rp = lle.ItchReplay(bm, session_bytes)
    assert rp.step(1000) == 1000 and rp.messages == 1000 and not rp.done
    open_ns = (9 * 3600 + 30 * 60) * 1_000_000_000
    rp.run_until(open_ns + 1_000_000_000)
    assert open_ns <= rp.timestamp < open_ns + 1_000_000_000
    mid_session = bm.book_by_symbol("AAPL").bbo()
    rp.run()
    assert rp.done and rp.messages == total and rp.offset == rp.size
    assert bm.book_by_symbol("AAPL").bbo().bid_price == full.book_by_symbol("AAPL").bbo().bid_price
    assert bm.stats() == full.stats()
    assert mid_session.two_sided


def test_generate_file_and_replay(tmp_path):
    path = tmp_path / "s.itch"
    info = lle.generate_itch(str(path), messages=50_000, symbols=3)
    assert path.stat().st_size == info["bytes"]
    bm = lle.BookManager()
    assert bm.process_file(str(path))["messages"] == info["messages"]
    assert len(bm.active_books()) == 3


def test_market_maker_backtest_accounting(session_bytes):
    cfg = lle.BacktestConfig(symbol="AAPL", timer_interval_ns=1_000_000, expected_orders=1 << 16)
    cfg.risk = lle.RiskLimits(max_position=2_000)
    mm = lle.InventoryMarketMaker(lle.MarketMakerParams(max_inventory=500, quote_size=100))
    r = lle.Backtester(cfg, mm).run_bytes(session_bytes)
    assert r.num_fills > 0 and r.orders_sent > 0
    f = r.fills
    signed = np.where(f["side"] > 0, f["qty"].astype(np.int64), -f["qty"].astype(np.int64))
    assert np.array_equal(np.cumsum(signed), f["position"])
    assert f["position"][-1] == r.position
    assert np.all(np.diff(f["ts"].astype(np.int64)) >= 0)
    assert np.abs(f["position"]).max() <= 2_000
    s = r.samples
    assert len(s["ts"]) > 0 and np.isfinite(s["pnl"]).all()
    assert "pnl=" in r.summary()


class CountingStrategy(lle.Strategy):
    def __init__(self):
        super().__init__()
        self.books = self.fills = self.timers = self.trades = 0
        self.updates = []
        self.order_id = 0
        self.rejected = None

    def on_book_update(self, ctx, bbo):
        self.books += 1
        if not bbo.two_sided:
            return
        if self.rejected is None:
            assert ctx.send_order(lle.Buy, bbo.bid_price, 10_000_000) == 0
            self.rejected = ctx.last_reject
        if not self.order_id:
            self.order_id = ctx.send_order(lle.Buy, bbo.bid_price, 100)

    def on_trade(self, ctx, side, price, qty):
        assert price > 0
        self.trades += 1

    def on_fill(self, ctx, fill):
        self.fills += 1
        assert fill.order_id == self.order_id

    def on_order_update(self, ctx, update):
        self.updates.append((update.order_id, update.status))
        if update.status == lle.OrderStatus.Live:
            mine = [o for o in ctx.open_orders() if o.id == update.order_id]
            assert len(mine) == 1 and mine[0].queue_ahead >= 0

    def on_timer(self, ctx, ts):
        self.timers += 1


def test_python_strategy_receives_callbacks(session_bytes):
    strat = CountingStrategy()
    cfg = lle.BacktestConfig(symbol="AAPL", timer_interval_ns=5_000_000, expected_orders=1 << 16)
    r = lle.Backtester(cfg, strat).run_bytes(session_bytes)
    assert strat.books > 100
    assert strat.trades > 0
    assert strat.timers > 0
    assert strat.rejected == "max_order_qty"
    assert r.rejects.get("max_order_qty") == 1
    assert strat.updates and strat.updates[0] == (strat.order_id, lle.OrderStatus.Live)
    assert strat.fills == r.num_fills


def test_python_exceptions_propagate(session_bytes):
    class Boom(lle.Strategy):
        def on_book_update(self, ctx, bbo):
            raise RuntimeError("boom")

    with pytest.raises(RuntimeError, match="boom"):
        lle.Backtester(lle.BacktestConfig(symbol="AAPL"), Boom()).run_bytes(session_bytes)


def test_config_kwargs_validation():
    lat = lle.LatencyModel(md_latency_ns=10, order_latency_ns=20)
    assert (lat.md_latency_ns, lat.order_latency_ns) == (10, 20)
    with pytest.raises(TypeError):
        lle.RiskLimits(not_a_field=1)


def test_backtest_helper_and_single_use(session_bytes):
    r = lle.backtest(session_bytes, "MSFT", expected_orders=1 << 16)
    assert r.messages > 0
    bt = lle.Backtester(lle.BacktestConfig(symbol="MSFT"), lle.InventoryMarketMaker())
    bt.run_bytes(session_bytes)
    with pytest.raises(Exception):
        bt.run_bytes(session_bytes)
