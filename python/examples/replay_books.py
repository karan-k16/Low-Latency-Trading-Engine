"""Replay a raw ITCH 5.0 file (real NASDAQ or synthetic) and print the busiest books.

    python python/examples/replay_books.py data/01302019.itch --top 10
    python python/examples/replay_books.py data/01302019.itch --depth AAPL --every-sec 60   # timeline
"""

import argparse

import lle


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--top", type=int, default=10)
    ap.add_argument("--limit-bytes", type=int, default=0)
    ap.add_argument("--depth", default="AAPL", help="symbol to print 5-level depth for")
    ap.add_argument("--every-sec", type=float, default=0, help="print --depth top of book every N seconds of feed time")
    args = ap.parse_args()

    if args.every_sec > 0:
        return timeline(args)

    bm = lle.BookManager()
    st = bm.process_file(args.path, args.limit_bytes)
    print(f"{st['messages']:,} messages in {st['seconds']:.2f}s ({st['msgs_per_sec'] / 1e6:.1f}M msgs/s)")
    print("book stats:", bm.stats())

    books = sorted((bm.book(i) for i in bm.active_books()), key=lambda b: b.order_count, reverse=True)
    print(f"\n{'symbol':8} {'orders':>8} {'bid':>10} {'ask':>10} {'spread':>8}")
    for b in books[: args.top]:
        q = b.bbo()
        print(f"{b.symbol:8} {b.order_count:8d} {q.bid_price:10.4f} {q.ask_price:10.4f} {q.spread:8.4f}")

    if args.depth in bm.symbols():
        b = bm.book_by_symbol(args.depth)
        print(f"\n{args.depth} depth")
        for (bp, bq, bn), (ap_, aq, an) in zip(b.depth(lle.Buy, 5), b.depth(lle.Sell, 5)):
            print(f"{bq:8d} ({bn:3d}) {bp:10.4f} | {ap_:<10.4f} ({an:3d}) {aq:8d}")


def timeline(args):
    """Step through the session with ItchReplay and sample one book on a feed-time grid."""
    bm = lle.BookManager()
    rp = lle.ItchReplay(bm, args.path)
    step_ns = int(args.every_sec * 1e9)
    t = (9 * 3600 + 30 * 60) * 1_000_000_000  # sample from the open
    rp.run_until(t)
    print(f"{'time':>8} {'bid':>10} {'ask':>10} {'bid_qty':>8} {'ask_qty':>8} {'orders':>7}")
    while not rp.done:
        t += step_ns
        rp.run_until(t)
        if args.depth not in bm.symbols():
            continue
        b = bm.book_by_symbol(args.depth)
        q = b.bbo()
        s = t // 1_000_000_000
        print(f"{s // 3600:02d}:{s // 60 % 60:02d}:{s % 60:02d} {q.bid_price:10.4f} {q.ask_price:10.4f} "
              f"{q.bid_qty:8d} {q.ask_qty:8d} {b.order_count:7d}")


if __name__ == "__main__":
    main()
