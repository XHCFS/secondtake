#!/bin/sh
# gives a name of NAMES a new value everywhere, files and the package folder included
# usage: ./rename.sh TOOL=newname TOOL_CLASS=Newname   any names of the file NAMES
set -e
cd "$(dirname "$0")"
[ $# -gt 0 ] || { sed -n '2,3p' "$0"; exit 1; }
for a in "$@"; do
    key=${a%%=*} new=${a#*=}
    old=$(sed -n "s/^$key=//p" NAMES)
    [ -n "$old" ] && [ -n "$new" ] || { echo "$key is not in NAMES or has no new value"; exit 1; }
    # sed -i has another form on macOS
    git grep -lIF -- "$old" -- . ':!LICENSE' | while read -r f; do sed "s/$old/$new/g" "$f" > "$f.new"; cat "$f.new" > "$f"; rm "$f.new"; done
    [ "$key" != TOOL ] || { git mv "src/$old" "src/$new"; git mv "tests/test_$old.py" "tests/test_$new.py"; }
    echo "$key: $old is $new now"
done
echo "draw the banner again: python tools/pictures.py"
