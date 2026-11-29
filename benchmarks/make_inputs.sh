#!/usr/bin/env bash
# Builds the replay inputs of the benchmarks from the downloaded market data and the generator.
# It lists every conversion (source, output, rough size), asks, then runs them one at a time and
# skips the outputs that exist. Every real stream gets a full file and a -clip copy (--clip-band 1000000,
# a band the v2.2.x libraries can hold).
#
# Usage: make_inputs.sh DATA_DIR OUT_DIR [--force] [--yes] [--build-dir DIR]
#   DATA_DIR   holds itch-2020-01-30, itch-2021-07-13, itch-2025-12-08 (each with its .gz) and
#              coinbase-btc-2026-11-01, coinbase-btc-2026-06-01, coinbase-btc-2025-12-01 (HH.ndjson.gz)
#   OUT_DIR    where the .rpl files (and their .json sidecars) go
#   --force    build outputs that exist again
#   --yes      skip the question
#   --build-dir  the CMake build with benchmarks/ in it (default: build next to this repository's src/)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
BUILD="${ROOT}/build"
CLIP_BAND=1000000
TABLES="${HERE}/calibration/itch-2025-12-08-top20.txt"
GEN_MESSAGES=10000000

usage() {
    echo "Usage: make_inputs.sh DATA_DIR OUT_DIR [--force] [--yes] [--build-dir DIR]" >&2
    exit "${1:-1}"
}

force=0
yes=0
positional=()
while (( $# > 0 )); do
    case "$1" in
        --force) force=1; shift ;;
        --yes) yes=1; shift ;;
        --build-dir) (( $# >= 2 )) || usage; BUILD="$2"; shift 2 ;;
        -h|--help) usage 0 ;;
        -*) echo "ERROR: unknown option $1" >&2; usage ;;
        *) positional+=("$1"); shift ;;
    esac
done
(( ${#positional[@]} == 2 )) || usage
DATA="${positional[0]}"
OUT="${positional[1]}"

ITCH="${BUILD}/benchmarks/convert/orderbook_itch2rpl"
COINBASE="${BUILD}/benchmarks/coinbase/orderbook_cb2rpl"
GEN="${BUILD}/benchmarks/gen/orderbook_gen"

# One conversion per line: NAME|KIND|SOURCE|ARGUMENTS|ROUGH SIZE
#   itch      SOURCE = folder in DATA with one .gz, ARGUMENTS go to orderbook_itch2rpl
#   coinbase  SOURCE = folder in DATA with HH.ndjson.gz, ARGUMENTS go to orderbook_cb2rpl
#   gen       SOURCE = the calibration tables, ARGUMENTS go to orderbook_gen
JOBS=()
addReal() {
    local name="$1" kind="$2" source="$3" arguments="$4" size="$5"
    JOBS+=("${name}|${kind}|${source}|${arguments}|${size}")
    JOBS+=("${name}-clip|${kind}|${source}|${arguments} --clip-band ${CLIP_BAND}|${size}")
}

addReal itch-2025-nvda   itch itch-2025-12-08 "--stock NVDA"  "about 0.2 GB"
addReal itch-2020-qqq    itch itch-2020-01-30 "--stock QQQ"   "about 0.1 GB"
addReal itch-2021-qqq    itch itch-2021-07-13 "--stock QQQ"   "about 0.1 GB"
addReal itch-2025-qqq    itch itch-2025-12-08 "--stock QQQ"   "about 0.1 GB"
addReal itch-2025-median itch itch-2025-12-08 "--median"      "under 0.05 GB"
addReal itch-2025-top500 itch itch-2025-12-08 "--top 500"     "up to 10 GB"
JOBS+=("itch-2025-nvda-slice|itch|itch-2025-12-08|--stock NVDA --max-bytes 2000000000|under 0.1 GB")
addReal cb-2026-11-01-btc coinbase coinbase-btc-2026-11-01 "--product BTC-USD" "about 0.5 GB"
addReal cb-2026-06-01-btc coinbase coinbase-btc-2026-06-01 "--product BTC-USD" "about 1 GB"
addReal cb-2025-12-01-btc coinbase coinbase-btc-2025-12-01 "--product BTC-USD" "about 1 GB"

JOBS+=("bg-typical|gen|${TABLES}|--preset typical --seed 1 --snapshot-only|under 0.01 GB")
JOBS+=("bg-large|gen|${TABLES}|--preset large --seed 1 --snapshot-only|under 0.01 GB")
for preset in typical large; do
    for drift in 0 1000 10000 100000; do
        label="${drift}"
        (( drift >= 1000 )) && label="$(( drift / 1000 ))k"
        JOBS+=("gen-${preset}-drift${label}|gen|${TABLES}|--preset ${preset} --seed 1 --messages ${GEN_MESSAGES} --drift ${drift} --verify|about 0.25 GB")
    done
done

field() {
    # field LINE N
    local IFS='|'
    local parts=($1)
    echo "${parts[$2]}"
}

# The input files of one job, as one word per line
sourceFiles() {
    local kind="$1" source="$2"
    case "${kind}" in
        itch) ls "${DATA}/${source}/"*.gz 2> /dev/null | head -n 1 ;;
        coinbase) ls "${DATA}/${source}/"[0-9][0-9].ndjson.gz 2> /dev/null ;;
        gen) [[ -f "${source}" ]] && echo "${source}" ;;
    esac || true
}

toolFor() {
    case "$1" in
        itch) echo "${ITCH}" ;;
        coinbase) echo "${COINBASE}" ;;
        gen) echo "${GEN}" ;;
    esac
}

needsBuild() {
    local name="$1"
    [[ -f "${OUT}/${name}.rpl" && -f "${OUT}/${name}.rpl.json" ]] && (( ! force )) && return 1
    return 0
}

echo "Conversions (data in ${DATA}, output in ${OUT}):"
todo=()
for job in "${JOBS[@]}"; do
    name="$(field "${job}" 0)"; kind="$(field "${job}" 1)"; source="$(field "${job}" 2)"
    size="$(field "${job}" 4)"
    if ! needsBuild "${name}"; then
        printf '  %-26s exists, skipped\n' "${name}.rpl"
        continue
    fi
    note=""
    [[ -z "$(sourceFiles "${kind}" "${source}")" ]] && note="  (source missing)"
    printf '  %-26s from %s, %s%s\n' "${name}.rpl" "${source##*/}" "${size}" "${note}"
    todo+=("${job}")
done

if (( ${#todo[@]} == 0 )); then
    echo "Nothing to build."
    exit 0
fi

if (( ! yes )); then
    printf "Build %d inputs into %s? [y/N] " "${#todo[@]}" "${OUT}"
    answer=""
    read -r answer || true
    case "${answer}" in
        y|Y|yes|YES) ;;
        *) echo "Nothing built."; exit 0 ;;
    esac
fi

mkdir -p "${OUT}"
failed=0
for job in "${todo[@]}"; do
    name="$(field "${job}" 0)"; kind="$(field "${job}" 1)"; source="$(field "${job}" 2)"
    arguments="$(field "${job}" 3)"
    tool="$(toolFor "${kind}")"
    files=()
    while IFS= read -r line; do [[ -n "${line}" ]] && files+=("${line}"); done < <(sourceFiles "${kind}" "${source}")

    if [[ ! -x "${tool}" ]]; then
        echo "ERROR: ${name}: ${tool} is not built" >&2; failed=1; continue
    fi
    if (( ${#files[@]} == 0 )); then
        echo "ERROR: ${name}: no source in ${DATA}/${source}" >&2; failed=1; continue
    fi

    output="${OUT}/${name}.rpl"
    echo "${name}: building"
    rm -f "${output}" "${output}.json"
    # Word splitting of the arguments is wanted here
    case "${kind}" in
        itch|coinbase) command=("${tool}" --out "${output}" --verify ${arguments} "${files[@]}") ;;
        gen) command=("${tool}" --tables "${source}" --out "${output}" ${arguments}) ;;
    esac
    if ! "${command[@]}"; then
        echo "ERROR: ${name} failed" >&2
        rm -f "${output}" "${output}.json"
        failed=1
    fi
done

(( failed == 0 )) || exit 1
echo "OK ${#todo[@]} inputs in ${OUT}"
