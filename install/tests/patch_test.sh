#!/bin/sh
# ============================================================================
# install/tests/patch_test.sh — the marked-block logic, on a computer.
#
# The installation's riskiest part is the way it changes the unit's own screens:
# a block between two marks, backed up, removable, and never a whole-file
# replace. This test runs that part against a tree of its own making — no unit,
# no firmware files, nothing from the unit at all — and checks that
#
#   1. a block lands right after the line the anchor names
#   2. running the installation again changes nothing
#   3. a file is patched once, never twice
#   4. unpatching gives the file back byte for byte
#   5. an anchor that does not match fails and leaves the file alone
#   6. a copy of the file is kept for emergencies
#
# usage: sh install/tests/patch_test.sh
# ============================================================================

set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$tmp/data" "$tmp/root/etc" "$tmp/root/usr"

# the two trees are looked for elsewhere, and nothing is mounted
NWR_BASE_DIR=$tmp/opt/nac_wave
NWR_DATA_DIR=$tmp/data
NWR_ROOT_DIR=$tmp/root
export NWR_BASE_DIR NWR_DATA_DIR NWR_ROOT_DIR
. "$HERE/../unit/nwr-common.sh"

checks=0
failed=0
ok() {
    checks=$((checks + 1))
    if [ "$1" != 1 ]; then
        failed=$((failed + 1))
        echo "FAIL  $2"
    fi
}

# A screen shaped like the unit's own in the way the installation cares about:
# a root with an id line, and something nested below it.
screen=$tmp/data/Screen.qml
cat > "$screen" <<'QML'
Item {
    id: idScreenUILogicZ5

    Item {
        id: inner
    }
}
QML
original=$(cat "$screen")

block=$tmp/block.qml
cat > "$block" <<'QML'
    // >>> NWR test
    Loader {
        id: nwrTest
    }
    // <<< NWR test
QML

anchor='^[[:space:]]*id:[[:space:]]*idScreenUILogicZ5[[:space:]]*$'

nwr_insert "$screen" "$anchor" "$block"
if grep -q '>>> NWR test' "$screen"; then ok 1 "the block is in the file"; else ok 0 "the block is in the file"; fi
if [ "$(sed -n '3p' "$screen")" = "    // >>> NWR test" ]; then
    ok 1 "the block starts right after the anchor line"
else
    ok 0 "the block starts right after the anchor line"
fi

patched=$(cat "$screen")
nwr_insert "$screen" "$anchor" "$block"
if [ "$patched" = "$(cat "$screen")" ]; then ok 1 "a second run changes nothing"; else ok 0 "a second run changes nothing"; fi
if [ "$(grep -c '>>> NWR test' "$screen")" = 1 ]; then
    ok 1 "the block is in the file exactly once"
else
    ok 0 "the block is in the file exactly once"
fi

nwr_unpatch "$screen"
if [ "$(cat "$screen")" = "$original" ]; then
    ok 1 "unpatching gives the file back byte for byte"
else
    ok 0 "unpatching gives the file back byte for byte"
fi

# An anchor that matches nothing has to fail, in a subshell of its own: the
# helpers stop the shell they run in when a file cannot be patched.
if ( nwr_insert "$screen" '^[[:space:]]*id:[[:space:]]*neverMatches[[:space:]]*$' "$block" ) 2>/dev/null; then
    ok 0 "a missing anchor fails"
else
    ok 1 "a missing anchor fails"
fi
if [ "$(cat "$screen")" = "$original" ]; then
    ok 1 "a failed insert leaves the file alone"
else
    ok 0 "a failed insert leaves the file alone"
fi

backup=$NWR_BACKUP_DIR/$(echo "$screen" | sed 's|^/||; s|/|_|g')
if [ -f "$backup" ]; then ok 1 "a copy of the patched file is kept"; else ok 0 "a copy of the patched file is kept"; fi
if [ "$(cat "$backup")" = "$original" ]; then ok 1 "the copy holds what the file held"; else ok 0 "the copy holds what the file held"; fi

# And once more, so that the copy cannot be overwritten by a fresh patch.
nwr_insert "$screen" "$anchor" "$block"
if [ "$(cat "$backup")" = "$original" ]; then ok 1 "the copy is never overwritten"; else ok 0 "the copy is never overwritten"; fi

# A file with a damaged block (opening mark without closing, or a stray
# closing mark) must be left untouched: unpatching it could delete stock lines.
bad=$tmp/data/Bad.qml
cat > "$bad" <<'QML'
Item {
    id: idScreenUILogicZ5
    // >>> NWR damaged
    stock after the opening mark
}
QML
bad_before=$(cat "$bad")
if ( nwr_unpatch "$bad" ) 2>/dev/null; then
    ok 0 "unpatching a damaged block fails"
else
    ok 1 "unpatching a damaged block fails"
fi
if [ "$(cat "$bad")" = "$bad_before" ]; then
    ok 1 "a damaged block is left untouched"
else
    ok 0 "a damaged block is left untouched"
fi
if ( nwr_insert "$bad" "$anchor" "$block" ) 2>/dev/null; then
    ok 0 "inserting into a file with a damaged block fails"
else
    ok 1 "inserting into a file with a damaged block fails"
fi
if [ "$(cat "$bad")" = "$bad_before" ]; then
    ok 1 "a failed insert over a damaged block leaves it untouched"
else
    ok 0 "a failed insert over a damaged block leaves it untouched"
fi

# The file's permission bits survive an insert and an unpatch, and no
# temporary files are left beside it or in the backup directory.
chmod 640 "$screen"
nwr_insert "$screen" "$anchor" "$block" >/dev/null
if [ "$(ls -ld "$screen" | awk '{print substr($1,2,9)}')" = "rw-r-----" ]; then
    ok 1 "insert keeps the file mode"
else
    ok 0 "insert keeps the file mode"
fi
nwr_unpatch "$screen" >/dev/null
if [ "$(ls -ld "$screen" | awk '{print substr($1,2,9)}')" = "rw-r-----" ]; then
    ok 1 "unpatch keeps the file mode"
else
    ok 0 "unpatch keeps the file mode"
fi
if ls "$tmp/data"/*.nwr-* "$tmp/data"/*.part >/dev/null 2>&1; then
    ok 0 "no temporary files remain beside the screen"
else
    ok 1 "no temporary files remain beside the screen"
fi
if ls "$NWR_BACKUP_DIR"/*.part >/dev/null 2>&1; then
    ok 0 "no partial backup remains"
else
    ok 1 "no partial backup remains"
fi

echo "$checks checks, $failed failed"
[ "$failed" = 0 ] || exit 1
