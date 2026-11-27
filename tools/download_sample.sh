#!/usr/bin/env bash
# Streams a NASDAQ TotalView-ITCH 5.0 sample day from emi.nasdaq.com,
# decompressing on the fly and keeping only the first MAX_BYTES so a slice of
# a real session is usable without downloading the full multi-GB file.
#
# usage: tools/download_sample.sh [FILE] [MAX_BYTES] [OUT]
#   FILE       default 01302019.NASDAQ_ITCH50.gz (see https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/)
#   MAX_BYTES  decompressed bytes to keep, default 1073741824 (1 GiB); 0 = whole day
#   OUT        default data/<date>.itch
#
# The slice starts at the beginning of the day (system events, stock directory,
# pre-market and the open). A partially written last message is ignored by the
# parser, so cutting at an arbitrary byte is fine.
set -eu

FILE="${1:-01302019.NASDAQ_ITCH50.gz}"
MAX_BYTES="${2:-1073741824}"
OUT="${3:-data/${FILE%%.*}.itch}"
URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/${FILE}"

mkdir -p "$(dirname "$OUT")"
echo "downloading ${URL}"
if [ "$MAX_BYTES" = "0" ]; then
  curl -fL --retry 3 "$URL" | gunzip -c > "$OUT"
else
  echo "keeping the first ${MAX_BYTES} decompressed bytes"
  # head closes the pipe early, which makes curl/gunzip exit with SIGPIPE; that is expected.
  set +o pipefail 2>/dev/null || true
  curl -fsL --retry 3 "$URL" 2>/dev/null | gunzip -c 2>/dev/null | head -c "$MAX_BYTES" > "$OUT" || true
fi

SIZE=$(wc -c < "$OUT" | tr -d ' ')
if [ "$SIZE" -lt 1000 ]; then
  echo "download failed (got ${SIZE} bytes)" >&2
  exit 1
fi
echo "wrote ${OUT} (${SIZE} bytes)"
