// Runs the inventory market maker over a raw ITCH file.
//
//   backtest_cli data/synthetic.itch --symbol AAPL --half-spread 1 --skew 0.5 --fills fills.csv

#include <cstdio>

#include "args.hpp"
#include "lle/backtest/backtester.hpp"
#include "lle/backtest/market_maker.hpp"

using namespace lle;

namespace {
constexpr const char* kUsage = R"(backtest_cli FILE --symbol SYM [options]
strategy:
  --size N             quote size (default 100)
  --half-spread T      base half-spread in ticks (default 1)
  --skew T             reservation shift in ticks per quote-size of inventory (default 0.5)
  --vol-mult X         half-spread widening per tick of volatility (default 1)
  --max-inv N          max inventory before one-sided quoting (default 1000)
  --improve            allow quoting inside the spread
  --timer-us N         on_timer interval in microseconds (default 0 = off)
latency (ns):
  --md-lat N --order-lat N --ack-lat N   (defaults 2000 / 3000 / 3000)
risk:
  --max-pos N --max-loss USD --max-rate N
output:
  --fills FILE         write fills as CSV
  --samples FILE       write the P&L time series as CSV)";
}

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  if (args.positional().empty()) args.fail("missing ITCH file");
  if (!args.has("symbol")) args.fail("missing --symbol");

  bt::MarketMakerParams mp;
  mp.quote_size = static_cast<uint32_t>(args.num("size", 100));
  mp.half_spread_ticks = args.real("half-spread", 1.0);
  mp.skew_ticks = args.real("skew", 0.5);
  mp.vol_spread_mult = args.real("vol-mult", 1.0);
  mp.max_inventory = args.num("max-inv", 1000);
  mp.improve = args.has("improve");

  bt::BacktestConfig cfg;
  cfg.symbol = args.str("symbol");
  cfg.latency.md_latency_ns = static_cast<uint64_t>(args.num("md-lat", 2000));
  cfg.latency.order_latency_ns = static_cast<uint64_t>(args.num("order-lat", 3000));
  cfg.latency.ack_latency_ns = static_cast<uint64_t>(args.num("ack-lat", 3000));
  cfg.timer_interval_ns = static_cast<uint64_t>(args.num("timer-us", 0)) * 1000;
  cfg.risk.max_position = args.num("max-pos", cfg.risk.max_position);
  cfg.risk.max_loss = args.real("max-loss", cfg.risk.max_loss);
  cfg.risk.max_orders_per_sec = static_cast<uint32_t>(args.num("max-rate", cfg.risk.max_orders_per_sec));

  try {
    bt::InventoryMarketMaker mm(mp);
    bt::Backtester bt(cfg, mm);
    const bt::BacktestResult r = bt.run_file(args.positional()[0]);
    std::printf("%s\n", r.summary().c_str());

    if (args.has("fills")) {
      std::FILE* f = std::fopen(args.str("fills").c_str(), "w");
      std::fprintf(f, "ts,order_id,side,price,qty,leaves,maker,fee,position\n");
      for (const auto& x : r.fills)
        std::fprintf(f, "%llu,%llu,%c,%.4f,%u,%u,%d,%.4f,%lld\n", static_cast<unsigned long long>(x.ts),
                     static_cast<unsigned long long>(x.order_id), x.side == book::Side::Buy ? 'B' : 'S',
                     x.price / 1e4, x.qty, x.leaves, x.maker ? 1 : 0, x.fee, static_cast<long long>(x.position_after));
      std::fclose(f);
    }
    if (args.has("samples")) {
      std::FILE* f = std::fopen(args.str("samples").c_str(), "w");
      std::fprintf(f, "ts,mid,position,pnl\n");
      for (const auto& s : r.samples)
        std::fprintf(f, "%llu,%.4f,%lld,%.4f\n", static_cast<unsigned long long>(s.ts), s.mid,
                     static_cast<long long>(s.position), s.pnl);
      std::fclose(f);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 1;
  }
  return 0;
}
