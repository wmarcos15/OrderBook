#!/bin/sh
# Downloads one free first-of-month day of Coinbase order-by-order messages from Tardis.
# The API serves one minute per request (offset = minutes from the day's start). Each minute is kept
# gzipped as served in OUT_DIR/minutes/MMMM.ndjson.gz (NDJSON lines: "local_timestamp message"), then
# joined into OUT_DIR/HH.ndjson.gz per hour. Rerun to resume.
# It says what it will fetch and asks first; nothing downloads without a yes.
#
# Usage: fetch_tardis.sh [--yes] SYMBOL DAY OUT_DIR
#   e.g. fetch_tardis.sh BTC-USD 2026-11-01 data/coinbase-btc-2026-11-01
set -eu

MINUTES=1440

usage() {
    echo "Usage: fetch_tardis.sh [--yes] SYMBOL DAY OUT_DIR" >&2
    echo "  e.g. fetch_tardis.sh BTC-USD 2026-11-01 data/coinbase-btc-2026-11-01" >&2
    exit "${1:-1}"
}

yes=0
while [ $# -gt 0 ]; do
    case "$1" in
        --yes) yes=1; shift ;;
        -h|--help) usage 0 ;;
        -*) echo "ERROR: unknown option $1" >&2; usage ;;
        *) break ;;
    esac
done
[ $# -eq 3 ] || usage
sym="$1"; day="$2"; out="$3"

case "$day" in
    [0-9][0-9][0-9][0-9]-[0-9][0-9]-01) ;;
    *) echo "ERROR: DAY must look like YYYY-MM-01 (only the first of a month is free)" >&2; exit 1 ;;
esac

echo "Will download:"
echo "  from:        https://api.tardis.dev/v1/data-feeds/coinbase (channels received, open, done, change, match, full_snapshot)"
echo "  symbol, day: $sym $day"
echo "  requests:    $MINUTES (one per minute, 10 s wait and up to 5 tries on a failure)"
echo "  size:        no size is announced; the BTC-USD days seen so far were 0.7 to 3.2 GB gzipped"
echo "  destination: $out/HH.ndjson.gz (24 files)"

if [ "$yes" -ne 1 ]; then
    printf "Continue? [y/N] "
    answer=""
    read -r answer || true
    case "$answer" in
        y|Y|yes|YES) ;;
        *) echo "Nothing downloaded."; exit 0 ;;
    esac
fi

mkdir -p "$out/minutes"
filters=$(python3 -I -c 'import json,sys,urllib.parse; print(urllib.parse.quote(json.dumps([{"channel":c,"symbols":[sys.argv[1]]} for c in ["received","open","done","change","match","full_snapshot"]])))' "$sym")
m=0
while [ $m -lt $MINUTES ]; do
    f="$out/minutes/$(printf %04d $m).ndjson.gz"
    if [ ! -s "$f" ] || ! gzip -t "$f" 2>/dev/null; then
        try=0
        until curl -sS -f -A "research-client" -H "Accept-Encoding: gzip" -o "$f.part" \
            "https://api.tardis.dev/v1/data-feeds/coinbase?from=${day}&offset=${m}&filters=$filters" \
            && gzip -t "$f.part"; do
            try=$((try + 1))
            [ $try -ge 5 ] && { echo "ERROR: failed minute $m" >&2; exit 1; }
            sleep 10
        done
        mv "$f.part" "$f"
    fi
    m=$((m + 1))
done

# Join the minutes of each hour
h=0
while [ $h -lt 24 ]; do
    hh=$(printf %02d $h)
    i=0
    : > "$out/$hh.ndjson.gz.part"
    while [ $i -lt 60 ]; do
        cat "$out/minutes/$(printf %04d $((h * 60 + i))).ndjson.gz" >> "$out/$hh.ndjson.gz.part"
        i=$((i + 1))
    done
    mv "$out/$hh.ndjson.gz.part" "$out/$hh.ndjson.gz"
    h=$((h + 1))
done
gzip -t "$out"/*.ndjson.gz
rm -r "$out/minutes"
echo "OK $sym $day $(du -sh "$out" | cut -f1)"
