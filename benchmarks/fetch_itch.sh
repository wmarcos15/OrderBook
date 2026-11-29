#!/bin/sh
# Downloads one Nasdaq ITCH file in 8 parallel parts, joins them and checks the gzip.
# It says what it will fetch and asks first; nothing downloads without a yes.
#
# Usage: fetch_itch.sh [--yes] FILE_NAME OUT_DIR
#   FILE_NAME  e.g. S120825-v50.txt.gz or 01302020.NASDAQ_ITCH50.gz
#   --yes      skip the question
set -eu

URL_BASE="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH"
PARTS=8

usage() {
    echo "Usage: fetch_itch.sh [--yes] FILE_NAME OUT_DIR" >&2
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
[ $# -eq 2 ] || usage
name="$1"; out="$2"
url="${URL_BASE}/${name}"

# Size of a file, portable between macOS and Linux
sizeOf() {
    wc -c < "$1" | tr -d ' '
}

size=$(curl -sI "$url" | awk 'tolower($1)=="content-length:" {print $2}' | tr -d '\r')
if [ -z "$size" ]; then
    echo "ERROR: cannot read the size of $url" >&2
    exit 1
fi

echo "Will download:"
echo "  from:        $url"
echo "  size:        $size bytes ($(( size / 1048576 )) MB)"
echo "  destination: $out/$name"
echo "  method:      $PARTS parallel parts, resumed if $out/parts exists"

if [ "$yes" -ne 1 ]; then
    printf "Continue? [y/N] "
    answer=""
    read -r answer || true
    case "$answer" in
        y|Y|yes|YES) ;;
        *) echo "Nothing downloaded."; exit 0 ;;
    esac
fi

mkdir -p "$out/parts"
chunk=$(( (size + PARTS - 1) / PARTS ))
i=0
while [ $i -lt $PARTS ]; do
    s=$(( i * chunk )); e=$(( (i + 1) * chunk - 1 ))
    [ $e -ge $size ] && e=$(( size - 1 ))
    (
        try=0
        while [ $try -lt 8 ]; do
            have=0
            [ -f "$out/parts/p$i" ] && have=$(sizeOf "$out/parts/p$i")
            [ $have -ge $(( e - s + 1 )) ] && break
            curl -s -r $(( s + have ))-$e "$url" >> "$out/parts/p$i" || true
            try=$(( try + 1 ))
        done
    ) &
    i=$(( i + 1 ))
done
wait

# Join the parts in order
: > "$out/$name.part"
i=0
while [ $i -lt $PARTS ]; do
    cat "$out/parts/p$i" >> "$out/$name.part"
    i=$(( i + 1 ))
done
got=$(sizeOf "$out/$name.part")
if [ "$got" -ne "$size" ]; then
    echo "ERROR: size mismatch $got != $size" >&2
    exit 1
fi
gzip -t "$out/$name.part"
mv "$out/$name.part" "$out/$name"
rm -r "$out/parts"
echo "OK $name $got"
