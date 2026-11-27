#!/usr/bin/env python3
"""Median (and min..max) of each e2e_latency metric across repeated runs.

    summarize_runs.py OUT.json run1.json run2.json ...
"""

import json
import statistics
import sys


def main():
    out, paths = sys.argv[1], sys.argv[2:]
    runs = [json.load(open(p)) for p in paths]
    summary = {"source": runs[0]["source"], "runs": len(runs), "messages": runs[0]["messages"]}
    print(f"{runs[0]['source']}: median of {len(runs)} runs (min..max)")
    for key in ("inline_throughput_mps", "pipeline_max_throughput_mps"):
        vals = [r[key] for r in runs]
        summary[key] = {"median": statistics.median(vals), "min": min(vals), "max": max(vals)}
        print(f"  {key:30s} {statistics.median(vals) / 1e6:7.2f}M  ({min(vals) / 1e6:.2f}..{max(vals) / 1e6:.2f})")
    for sec in ("service_time", "inline_wire_to_book", "pipeline_wire_to_book"):
        summary[sec] = {}
        cells = []
        for pct in ("p50", "p90", "p99", "p99_9", "p99_99"):
            vals = [r[sec][pct] for r in runs]
            med = statistics.median(vals)
            summary[sec][pct] = {"median": med, "min": min(vals), "max": max(vals)}
            cells.append(f"{pct}={med:.0f} ({min(vals):.0f}..{max(vals):.0f})")
        print(f"  {sec:22s} ns: " + "  ".join(cells))
    json.dump(summary, open(out, "w"), indent=2)


if __name__ == "__main__":
    main()
