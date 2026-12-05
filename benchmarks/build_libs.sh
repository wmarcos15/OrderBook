#!/usr/bin/env bash
# Builds one benchmark library per spec, from a git revision or the working tree.
#
# Usage: build_libs.sh [--out DIR] SPEC...
#   SPEC = NAME=REV[+PATCH.diff][:opt,...]
#   REV  = a git rev, or . for the working tree
#   opt  = labels | feed | reverse | shuffle=SEED | align64 | api=N
# Standard set:
#   build_libs.sh v1.0.0 v2.0.0 v2.1.0 v2.2.0 v2.2.1 v2.3.0 v2.3.1 main=. main-labels=.:labels
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
CXX="${CXX:-c++}"
BUILD="${ROOT}/build-bench"
OUT="${BUILD}/libs"

BASE_FLAGS=(-std=c++20 -O3 -DNDEBUG -fPIC -fvisibility=hidden -fvisibility-inlines-hidden)

usage() {
    echo "Usage: build_libs.sh [--out DIR] SPEC..." >&2
    echo "  SPEC = NAME=REV[+PATCH.diff][:labels,feed,reverse,shuffle=SEED,align64,api=N]" >&2
    exit 1
}

sha256() {
    if command -v sha256sum > /dev/null; then sha256sum "$@" | cut -d' ' -f1
    else shasum -a 256 "$@" | cut -d' ' -f1
    fi
}

# 1 for v1 (no namespace), 4 when the engine rejects bad orders, 3 when the book has a price window, 2 otherwise
detectApi() {
    local lib="$1"
    if [[ -d "${lib}/orderbook" ]]; then lib="${lib}/orderbook"; fi

    if ! grep -q 'namespace orderbook' "${lib}/types.hpp"; then echo 1
    elif grep -q 'RejectReason' "${lib}/types.hpp"; then echo 4
    elif grep -q 'windowSize' "${lib}/orderbook.hpp"; then echo 3
    else echo 2
    fi
}

# Order of the object files for reverse and shuffle
orderObjects() {
    local mode="$1"; shift
    case "${mode}" in
        reverse) printf '%s\n' "$@" | awk '{lines[NR] = $0} END {for (i = NR; i >= 1; --i) print lines[i]}' ;;
        shuffle=*) printf '%s\n' "$@" | python3 -I -c '
import random, sys
seed = int(sys.argv[1])
lines = sys.stdin.read().split("\n")[:-1]
random.Random(seed).shuffle(lines)
print("\n".join(lines))' "${mode#shuffle=}" ;;
        *) printf '%s\n' "$@" ;;
    esac
}

compile() {
    # compile SRC OBJ FLAGS...
    local src="$1" obj="$2"; shift 2
    "${CXX}" "$@" -c "${src}" -o "${obj}"
}

buildOne() {
    local spec="$1"
    local opts=""
    local rest="${spec}"
    if [[ "${rest}" == *:* ]]; then opts="${rest#*:}"; rest="${rest%%:*}"; fi

    # A bare tag is its own name and rev
    local name="${rest%%=*}"
    if [[ "${rest}" == *=* ]]; then rest="${rest#*=}"; fi

    local patch=""
    if [[ "${rest}" == *+* ]]; then patch="${rest#*+}"; rest="${rest%%+*}"; fi
    local rev="${rest}"

    local labels=0 feed=0 order="" align=0 apiOverride=""
    local IFS=','
    for opt in ${opts}; do
        case "${opt}" in
            labels) labels=1 ;;
            feed) feed=1 ;;
            reverse) order="reverse" ;;
            shuffle=*) order="${opt}" ;;
            align64) align=1 ;;
            api=*) apiOverride="${opt#api=}" ;;
            "") ;;
            *) echo "ERROR: unknown option ${opt} in ${spec}" >&2; exit 1 ;;
        esac
    done
    unset IFS

    # Source export
    local src="${BUILD}/src/${name}"
    rm -rf "${src}"
    mkdir -p "${src}"
    local commit
    if [[ "${rev}" == "." ]]; then
        mkdir -p "${src}/src"
        cp -R "${ROOT}/src/lib" "${src}/src/lib"
        commit="$(git -C "${ROOT}" rev-parse HEAD)"
        if [[ -n "$(git -C "${ROOT}" status --porcelain -- src/lib)" ]]; then commit="${commit}+dirty"; fi
    else
        git -C "${ROOT}" archive "${rev}" src/lib | tar -x -C "${src}"
        commit="$(git -C "${ROOT}" rev-parse "${rev}^{commit}")"
    fi
    local lib="${src}/src/lib"

    if [[ -n "${patch}" ]]; then
        [[ "${patch}" = /* ]] || patch="${ROOT}/${patch}"
        git -C "${src}" apply "${patch}"
        commit="${commit}+diff:$(sha256 "${patch}")"
    fi

    local api="${apiOverride:-$(detectApi "${lib}")}"
    echo "${name}: rev ${rev}, commit ${commit}, api ${api}"

    # Flags, the same for every library
    local flags=("${BASE_FLAGS[@]}" "-DBENCH_API=${api}")
    local flagText="${BASE_FLAGS[*]}"
    if (( labels )); then
        flags+=(-DORDERBOOK_BENCH_COUNTERS -DBENCH_LABELS)
        flagText+=" labels"
    fi
    if (( feed )); then
        flags+=(-DBENCH_FEED)
        flagText+=" feed"
    fi
    if (( align )); then
        flags+=(-falign-functions=64)
        flagText+=" align64"
    fi
    [[ -n "${order}" ]] && flagText+=" ${order}"

    # Object files, one file at a time
    local objDir="${BUILD}/obj/${name}"
    rm -rf "${objDir}"
    mkdir -p "${objDir}" "${OUT}"

    local objects=() file obj
    for file in "${lib}"/*.cpp; do
        obj="${objDir}/engine-$(basename "${file}" .cpp).o"
        compile "${file}" "${obj}" "${flags[@]}" -I"${lib}"
        objects+=("${obj}")
    done

    local nameDefines=(
        "-DBENCH_LIB_NAME=\"${name}\""
        "-DBENCH_LIB_COMMIT=\"${commit}\""
        "-DBENCH_LIB_FLAGS=\"${flagText}\""
    )
    for file in "${HERE}"/lib/*.cpp; do
        obj="${objDir}/bench-$(basename "${file}" .cpp).o"
        compile "${file}" "${obj}" "${flags[@]}" "${nameDefines[@]}" \
                -I"${lib}" -I"${HERE}/lib" -I"${HERE}/harness"
        objects+=("${obj}")
    done

    # Link
    local sorted=()
    while IFS= read -r line; do sorted+=("${line}"); done < <(orderObjects "${order}" "${objects[@]}")
    if [[ -n "${order}" ]]; then
        echo "${name}: object order (${order}):"
        printf '  %s\n' "${sorted[@]##*/}"
    fi

    local linkFlag="-shared" extension="so"
    if [[ "$(uname)" == "Darwin" ]]; then linkFlag="-dynamiclib"; extension="dylib"; fi
    local output="${OUT}/libbench-${name}.${extension}"
    "${CXX}" "${linkFlag}" "${sorted[@]}" -o "${output}"
    echo "${name}: built ${output}"
}

SPECS=()
while (( $# > 0 )); do
    case "$1" in
        --out) (( $# >= 2 )) || usage; OUT="$(mkdir -p "$2" && cd "$2" && pwd)"; shift 2 ;;
        -h|--help) usage ;;
        -*) echo "ERROR: unknown option $1" >&2; usage ;;
        *) SPECS+=("$1"); shift ;;
    esac
done
(( ${#SPECS[@]} > 0 )) || usage

for spec in "${SPECS[@]}"; do buildOne "${spec}"; done
