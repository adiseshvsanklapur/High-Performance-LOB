#!/usr/bin/env bash
#
# get_itch.sh — download one day of raw Nasdaq TotalView-ITCH 5.0.
#
# Nasdaq publishes free full-day sample files (every symbol, tens of millions of
# messages). They are large: ~1.5 GB gzip, ~5 GB uncompressed. This script does
# NOT run automatically — it downloads a multi-GB file, so invoke it yourself.
#
# Usage:   scripts/get_itch.sh [YYYYMMDD]
# Example: scripts/get_itch.sh 01302020
#
# After it completes you get data/<date>.NASDAQ_ITCH50, which you replay with:
#   ./build/lob_itch_replay --file data/<date>.NASDAQ_ITCH50 --locate <N>
# Find a symbol's stock-locate code from the 'R' (Stock Directory) messages near
# the start of the file (the parser exposes them; a locate of 1-few thousand is
# typical). AAPL is a good first target.
#
set -euo pipefail
DATE="${1:-01302020}"
BASE="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH"
FILE="${DATE}.NASDAQ_ITCH50"
DEST_DIR="$(cd "$(dirname "$0")/.." && pwd)/data"
mkdir -p "$DEST_DIR"

echo "Downloading ${FILE}.gz (~1.5 GB) ..."
curl -fL --progress-bar "${BASE}/${FILE}.gz" -o "${DEST_DIR}/${FILE}.gz"
echo "Decompressing (~5 GB) ..."
gunzip -f "${DEST_DIR}/${FILE}.gz"
echo "Done: ${DEST_DIR}/${FILE}"
echo "Replay:  ./build/lob_itch_replay --file ${DEST_DIR}/${FILE} --locate <N>"
