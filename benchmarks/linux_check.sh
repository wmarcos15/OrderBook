#!/usr/bin/env bash
# Checks the benchmarks on Linux. Run it inside the gcc:15 image, from the repository:
#   docker run --rm -v "$PWD":/src -w /src gcc:15 benchmarks/linux_check.sh
#
# It installs cmake, zlib1g-dev and python3, builds everything, runs the tests, builds the v2.3.0 and main
# libraries, makes small generated inputs and runs a short session (two libraries, two rounds) on them:
# one replay and the scenarios. The real market data is not needed.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
WORK="${WORK:-/tmp/orderbook-linux}"
BUILD="${WORK}/build"
LIBS="${WORK}/libs"
INPUTS="${WORK}/inputs"
DATA="${WORK}/data"
TABLES="${HERE}/calibration/itch-2025-12-08-top20.txt"

echo "== packages"
apt-get update -qq
apt-get install -y -qq cmake zlib1g-dev python3 > /dev/null

# Git refuses a repository owned by another user (the mounted folder)
git config --global --add safe.directory "${ROOT}"

echo "== build"
cmake -DCMAKE_BUILD_TYPE=Release -S "${ROOT}" -B "${BUILD}"
cmake --build "${BUILD}" -j 2

echo "== tests"
(cd "${BUILD}" && ctest --output-on-failure -j 2)
(cd "${HERE}" && python3 -I -m unittest discover -s . -p '*_test.py')

echo "== libraries"
"${HERE}/build_libs.sh" --out "${LIBS}" v2.3.0 main=.

echo "== inputs"
mkdir -p "${INPUTS}"
GEN="${BUILD}/benchmarks/gen/orderbook_gen"
"${GEN}" --tables "${TABLES}" --preset typical --seed 1 --snapshot-only --out "${INPUTS}/bg-typical.rpl"
"${GEN}" --tables "${TABLES}" --preset typical --seed 1 --messages 2000000 --warmup 500000 --verify \
    --out "${INPUTS}/gen-small.rpl"

echo "== session"
PLAN="${WORK}/smoke-linux.json"
cat > "${PLAN}" << 'JSON'
{
  "name": "smoke-linux",
  "libs": ["v2.3.0", "main"],
  "rounds": 2,
  "seed": 1,
  "inputs": [
    {"name": "gen-small", "file": "gen-small.rpl", "passes": ["check", "speed", "memory"]},
    {"name": "scn-typical", "scenario": "all@typical", "background": "bg-typical.rpl", "passes": ["check", "speed"]}
  ]
}
JSON
python3 -I "${HERE}/run_session.py" "${PLAN}" --out "${DATA}" --driver "${BUILD}/benchmarks/driver/orderbook_bench" \
    --lib-dir "${LIBS}" --inputs-dir "${INPUTS}" --caffeinated

echo "== result"
session="$(ls -d "${DATA}"/* | tail -n 1)"
python3 -I - "${session}" << 'PY'
import csv, sys
rows = list(csv.DictReader(open(sys.argv[1] + "/runs.csv")))
bad = [row for row in rows if row["exit_code"] not in ("0", "10")]
print(f"{len(rows)} runs, {len(bad)} failed")
for row in bad:
    print("FAILED", row["run_id"], row["exit_code"], row["reason"])
sys.exit(1 if bad else 0)
PY
echo "Linux check passed"
