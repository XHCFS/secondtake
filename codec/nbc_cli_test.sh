#!/bin/sh
# usage: nbc_cli_test.sh NBC
set -eu
nbc=$1
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT

fail() { echo "nbc_cli_test: $1" >&2; exit 1; }

# npy SHAPE SAMPLES writes a movie of random samples with the header numpy gives it
npy() {
    printf '\223NUMPY\001\000\166\000'
    printf '%-117s\n' "{'descr': '<u2', 'fortran_order': False, 'shape': ($1), }"
    head -c $(($2 * 2)) /dev/urandom
}

npy '12, 8, 9' 864 > "$d/a.npy"
"$nbc" "$d/a.npy" "$d/a.nbc" > /dev/null
"$nbc" -d "$d/a.nbc" "$d/b.npy" > /dev/null
cmp "$d/a.npy" "$d/b.npy" || fail "round trip"

npy '2, 1, 1' 2 > "$d/tiny.npy"
npy '2, 1, 70000' 140000 > "$d/wide.npy"
for f in tiny wide; do
    "$nbc" "$d/$f.npy" "$d/$f.nbc" > /dev/null
    "$nbc" -d "$d/$f.nbc" "$d/b.npy" > /dev/null
    cmp "$d/$f.npy" "$d/b.npy" || fail "round trip of $f frames"
done

cp "$d/a.npy" "$d/same.npy"
"$nbc" "$d/same.npy" "$d/same.npy" 2> /dev/null && fail "wrote over its input"
cmp "$d/a.npy" "$d/same.npy" || fail "input changed"

npy '3, 4, 8, 9' 864 > "$d/four.npy"
"$nbc" "$d/four.npy" "$d/four.nbc" 2> /dev/null && fail "took a movie with four dimensions"

npy '4294967297, 8, 9' 864 > "$d/huge.npy"
"$nbc" "$d/huge.npy" "$d/huge.nbc" 2> /dev/null && fail "took a frame count that does not fit"

cp "$d/a.nbc" "$d/kept.nbc"
head -c -3 "$d/a.npy" > "$d/short.npy"
"$nbc" "$d/short.npy" "$d/kept.nbc" 2> /dev/null && fail "took a cut movie"
cmp "$d/a.nbc" "$d/kept.nbc" || fail "output lost to a cut movie"

head -c -3 "$d/a.nbc" > "$d/cut.nbc"
"$nbc" -d "$d/cut.nbc" "$d/cut.npy" 2> /dev/null && fail "took a cut file"
{ npy '11, 8, 9' 0; tail -c +129 "$d/a.npy" | head -c 1584; } | cmp - "$d/cut.npy" || fail "good frames of a cut file"

head -c 17 "$d/wide.nbc" > "$d/cut.nbc"
"$nbc" -d "$d/cut.nbc" "$d/cut.npy" 2> /dev/null && fail "took a file cut inside a packet size"
{ head -c 16 "$d/wide.nbc"; printf '\377\377\377\377\001'; } > "$d/long.nbc"
"$nbc" -d "$d/long.nbc" "$d/cut.npy" 2> /dev/null && fail "took a packet size of five bytes"

{ cat "$d/a.nbc"; printf '\377\377\377\177'; } > "$d/long.nbc"
(ulimit -v 150000; "$nbc" -d "$d/long.nbc" "$d/b.npy" 2> /dev/null) && fail "took a packet of 256 MB"
cmp "$d/a.npy" "$d/b.npy" || fail "good frames before a packet of 256 MB"

npy '40, 48, 48' 92160 > "$d/noise.npy"
"$nbc" "$d/noise.npy" "$d/noise.nbl" 5 > /dev/null
[ "$(head -c 4 "$d/noise.nbl")" = NBL1 ] || fail "not a lossy file"
[ $(($(wc -c < "$d/noise.nbl") * 5)) -le 184320 ] || fail "larger than asked for"
"$nbc" -d "$d/noise.nbl" "$d/b.npy" > /dev/null
[ "$(wc -c < "$d/b.npy")" = "$(wc -c < "$d/noise.npy")" ] || fail "frames of a lossy file"
cmp -n 128 "$d/noise.npy" "$d/b.npy" || fail "header of a lossy file"
head -c 30000 "$d/noise.nbl" > "$d/cut.nbl"
"$nbc" -d "$d/cut.nbl" "$d/cut.npy" 2> /dev/null && fail "took a cut lossy file"

"$nbc" "$d/a.npy" "$d/exact.nbl" 20 > /dev/null
"$nbc" -d "$d/exact.nbl" "$d/b.npy" > /dev/null
cmp "$d/a.npy" "$d/b.npy" || fail "movie that cannot be made that small"

{ npy '40, 48, 48' 0; head -c 184320 /dev/zero; } > "$d/zeros.npy"
"$nbc" "$d/zeros.npy" "$d/zeros.nbl" 20 > /dev/null
[ "$(head -c 4 "$d/zeros.nbl")" = NBC3 ] || fail "lossy although the lossless file is small enough"

# change one byte of the last checksum, leaving the packet sizes intact
for f in a.nbc noise.nbl; do
    byte=$(tail -c 1 "$d/$f" | od -An -tu1)
    { head -c -1 "$d/$f"; printf "\\$(printf '%03o' "$((byte ^ 1))")"; } > "$d/bad"
    "$nbc" -d "$d/bad" "$d/bad.npy" 2> "$d/error" && fail "missed damage in $f"
    grep -q checksum "$d/error" || fail "no checksum error for $f"
done

# the tiny file has a one-byte size before the first packet
flags=$(dd if="$d/tiny.nbc" bs=1 skip=17 count=1 2>/dev/null | od -An -tu1)
{ head -c 17 "$d/tiny.nbc"; printf "\\$(printf '%03o' "$((flags ^ 192))")"; tail -c +19 "$d/tiny.nbc"; } > "$d/bad"
"$nbc" -d "$d/bad" "$d/bad.npy" 2> "$d/error" && fail "accepted a packet with checksum flags flipped"
grep -q checksum "$d/error" || fail "no error for flipped checksum flags"

echo "nbc_cli_test: ok"
