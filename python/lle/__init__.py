"""Low-latency NASDAQ ITCH 5.0 engine.

C++20 core exposed through pybind11:

- ``BookManager``: replay raw ITCH files into full-depth order books for every symbol.
- ``ItchReplay``: step through a session incrementally (by message count or feed time).
- ``generate_itch`` / ``generate_itch_bytes``: deterministic synthetic ITCH sessions.
- ``Backtester``: event-driven, queue-aware market-making simulator. Strategies
  subclass ``Strategy`` in Python or use the built-in ``InventoryMarketMaker``.

Prices are float dollars on the Python side.
"""

from ._core import (
    Backtester,
    BacktestConfig,
    BacktestResult,
    Bbo,
    BookManager,
    FeeModel,
    Fill,
    InventoryMarketMaker,
    ItchReplay,
    LatencyModel,
    MarketMakerParams,
    OrderBook,
    OrderStatus,
    OrderUpdate,
    RiskLimits,
    Side,
    SimOrder,
    Strategy,
    StrategyContext,
    generate_itch,
    generate_itch_bytes,
)

Buy = Side.Buy
Sell = Side.Sell


def _accept_kwargs(cls):
    """Let plain config structs be built as Cls(field=value, ...)."""
    base_init = cls.__init__

    def __init__(self, *args, **kwargs):
        base_init(self, *args)
        for key, value in kwargs.items():
            if not hasattr(self, key):
                raise TypeError(f"{cls.__name__} has no field {key!r}")
            setattr(self, key, value)

    cls.__init__ = __init__
    return cls


for _cls in (BacktestConfig, LatencyModel, FeeModel, RiskLimits, MarketMakerParams):
    _accept_kwargs(_cls)


def backtest(data, symbol, strategy=None, **config):
    """Convenience wrapper: run ``strategy`` (default InventoryMarketMaker) over
    ``data`` (a path to a raw ITCH file, or bytes) trading ``symbol``."""
    cfg = BacktestConfig(symbol=symbol, **config)
    strategy = strategy if strategy is not None else InventoryMarketMaker()
    bt = Backtester(cfg, strategy)
    if isinstance(data, (bytes, bytearray)):
        return bt.run_bytes(bytes(data))
    return bt.run_file(str(data))


__all__ = [name for name in dir() if not name.startswith("_")]
