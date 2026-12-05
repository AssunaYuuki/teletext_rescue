#!/bin/sh
# Optional Linux hardware smoke test. Leaves the device's input and standard alone.
# Usage: sh cpp/tests/live-vbi.sh path/to/trcli [/dev/vbi0]
set -eu
cli=${1:?supply the built trcli executable}
dev=${2:-/dev/vbi0}
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
export LC_ALL=C
fmt=$(v4l2-ctl -d "$dev" --get-fmt-vbi)
bytes=$(printf '%s\n' "$fmt" | awk '/Samples per Line/ {w=$NF} /Count (1st|2nd) Field/ {h+=$NF} END {print w*h}')
test "$bytes" -gt 0
if "$cli" --capture "$dir/reject.vbi" --device /dev/null; then exit 1; fi
test ! -e "$dir/reject.vbi"
"$cli" --capture "$dir/test.vbi" --device "$dev" --seconds 3
size=$(wc -c < "$dir/test.vbi")
test "$size" -ge "$bytes" && test $((size % bytes)) -eq 0 || exit 1
test -s "$dir/test.vbi.info"
test -f "$dir/test.t42"
printf '%s whole frames, %s decoded packet bytes (may be zero without teletext)\n' "$((size / bytes))" "$(wc -c < "$dir/test.t42")"
