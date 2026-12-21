# ============================================================================
# NacWave Reborn — shared helpers of the unit side (run as root on the unit).
#
# Sourced by apply.sh. Plain POSIX sh for the unit's own shell (busybox ash):
# no arrays, no "local", no "command".
#
# Where things go:
#
#   /opt/nac_wave/                     persistent: our files, the configuration,
#                                      the backups, the built programs
#   the unit's own UI data             our screens' components, placed in the
#                                      same directory as the stock screens that
#                                      load them, so the engine resolves them
#                                      by a sibling path
#   the ambiance asset set             our entry icon, in the three states the
#                                      theme resolves from the base name
#   the root filesystem's partition    the boot file for the core service
#
# Every stock file is only ever changed by inserting a block between two marks,
# and only that block is ever removed again: files are never replaced or
# restored as a whole, so changes another tool made in them survive. A copy of
# every file we touch is kept in /opt/nac_wave/backup for emergencies.
# ============================================================================

# Set NWR_BASE_DIR / NWR_DATA_DIR / NWR_ROOT_DIR only for a test on a computer:
# with them the two trees are looked for elsewhere and nothing is mounted.
# NWR_PAYLOAD_DIR / NWR_SESSION_DIR let a test keep the payload and session
# state away from the real /tmp/nwr-install and /var/volatile.
NWR_BASE=${NWR_BASE_DIR:-/opt/nac_wave}
NWR_DATA_DIR=${NWR_DATA_DIR:-}
NWR_ROOT_DIR=${NWR_ROOT_DIR:-}
NWR_QML_DIR=$NWR_BASE/qml
NWR_BIN_DIR=$NWR_BASE/bin
NWR_LIB_DIR=$NWR_BASE/lib
NWR_CONFIG_DIR=$NWR_BASE/config
NWR_BACKUP_DIR=$NWR_BASE/backup
NWR_PAYLOAD=${NWR_PAYLOAD_DIR:-/tmp/nwr-install}
NWR_SESSION_DIR=${NWR_SESSION_DIR:-/var/volatile/nwr}

# The two marks that fence our blocks. They are also written out literally in
# the awk program that removes a block: some awks -- the one on macOS, for
# instance -- mishandle a -v value that contains ">", and these are constants.
NWR_MARK_OPEN=">>> NWR"
NWR_MARK_CLOSE="<<< NWR"

nwr_say() { echo "[NWR/unit] $*"; }
nwr_die() { echo "[NWR/unit] ERROR: $*" >&2; exit 1; }

# ---------------------------------------------------------------------------
# The unit's own trees
# ---------------------------------------------------------------------------

# The UI data: the unit's screens and their assets live here.
nwr_datastore() {
    if [ -n "$NWR_DATA_DIR" ]; then echo "$NWR_DATA_DIR"; return 0; fi
    for p in /media/datastore/ui /mnt/mmc_ovip/media/datastore/ui; do
        [ -d "$p" ] && { echo "$p"; return 0; }
    done
    return 1
}

# The root filesystem's own partition, seen as a plain tree. Writes through it
# land on the partition, which is what survives a reboot (the running root is
# read-only with a memory layer over it).
nwr_rootpart() {
    if [ -n "$NWR_ROOT_DIR" ]; then echo "$NWR_ROOT_DIR"; return 0; fi
    for p in /mnt/mmc_ovip; do
        [ -d "$p/etc" ] && [ -d "$p/usr" ] && { echo "$p"; return 0; }
    done
    return 1
}

NWR_DATA=$(nwr_datastore) || nwr_die "the unit's UI data was not found"
NWR_ROOT=$(nwr_rootpart) || nwr_die "the root filesystem's partition was not found"

# The screens this tool patches, under the UI data.
nwr_statusbar_file() {
    echo "$NWR_DATA/HMIApplications/UIFramework/UIFwkApplications/HMIInternalApplication/qml/StatusBar/ScreenUILogicZ4.qml"
}
nwr_internet_file() {
    echo "$NWR_DATA/HMIApplications/Conn/Internet/qml/InternetHMILib/INTERNET_0006SkinLogic.qml"
}

# Where our components go: beside the stock screens that load them.
nwr_statusbar_qml_dir() { echo "$(dirname "$(nwr_statusbar_file)")/nwr"; }
nwr_internet_qml_dir() { echo "$(dirname "$(nwr_internet_file)")/nwr"; }

# ---------------------------------------------------------------------------
# Read-write access, and putting it back
# ---------------------------------------------------------------------------

nwr_rw_enabled=0

nwr_rw() {
    [ "$nwr_rw_enabled" = 1 ] && return 0
    if [ -n "$NWR_ROOT_DIR" ]; then
        nwr_rw_enabled=1
        return 0
    fi
    mount -o remount,rw "$NWR_ROOT" 2>/dev/null || mount -o remount,rw / 2>/dev/null \
        || nwr_die "cannot remount the root filesystem read-write"
    nwr_rw_enabled=1
    nwr_say "the unit's filesystem is read-write"
}

nwr_ro() {
    [ "$nwr_rw_enabled" = 1 ] || return 0
    if [ -n "$NWR_ROOT_DIR" ]; then
        nwr_rw_enabled=0
        return 0
    fi
    sync
    mount -o remount,ro "$NWR_ROOT" 2>/dev/null || true
    nwr_rw_enabled=0
}

# ---------------------------------------------------------------------------
# Marked blocks
# ---------------------------------------------------------------------------

# nwr_patched FILE -> 0 when our block is in it
nwr_patched() {
    grep -q -- "$NWR_MARK_OPEN" "$1" 2>/dev/null
}

# nwr_backup FILE — one copy per file, never overwritten
nwr_backup() {
    mkdir -p "$NWR_BACKUP_DIR"
    name=$(echo "$1" | sed 's|^/||; s|/|_|g')
    [ -f "$NWR_BACKUP_DIR/$name" ] || cp "$1" "$NWR_BACKUP_DIR/$name"
}

# nwr_insert FILE ANCHOR_REGEX BLOCK_FILE
# Inserts the block (which carries its own marks) after the first line matching
# the anchor. Does nothing when the file is already patched.
nwr_insert() {
    file=$1
    anchor=$2
    block=$3
    [ -f "$file" ] || nwr_die "not found: $file"
    [ -f "$block" ] || nwr_die "block not found: $block"
    # One file can carry more than one of our blocks (two different screens
    # share INTERNET_0006), so "already there" is about this block, not about
    # the file: the block's own first line is what is looked for.
    mark=$(head -n 1 "$block")
    if [ -n "$mark" ] && grep -qF -- "$mark" "$file" 2>/dev/null; then
        nwr_say "already there: $(basename "$block") in $file"
        return 0
    fi
    nwr_backup "$file"
    nwr_rw
    tmp=$file.nwr-new
    awk -v anchor="$anchor" -v block="$block" '
        { print }
        !done && $0 ~ anchor {
            done = 1
            while ((getline line < block) > 0) print line
            close(block)
        }
        END { if (!done) exit 3 }
    ' "$file" > "$tmp" || { rm -f "$tmp"; nwr_die "the anchor was not found in $file"; }
    cat "$tmp" > "$file"
    rm -f "$tmp"
    nwr_say "patched: $file"
}

# nwr_unpatch FILE — removes our block and the marks, nothing else
nwr_unpatch() {
    file=$1
    [ -f "$file" ] || return 0
    nwr_patched "$file" || return 0
    nwr_rw
    tmp=$file.nwr-old
    awk '
        index($0, ">>> NWR") { skip = 1; next }
        index($0, "<<< NWR") { skip = 0; next }
        skip == 0 { print }
    ' "$file" > "$tmp"
    cat "$tmp" > "$file"
    rm -f "$tmp"
    nwr_say "unpatched: $file"
}

# ---------------------------------------------------------------------------
# Our files
# ---------------------------------------------------------------------------

nwr_mkdirs() {
    mkdir -p "$NWR_QML_DIR" "$NWR_BIN_DIR" "$NWR_LIB_DIR" "$NWR_CONFIG_DIR" "$NWR_BACKUP_DIR"
}

# nwr_copy SRC DST — replaced atomically, so a running service can be refreshed
nwr_copy() {
    [ -f "$1" ] || nwr_die "not found: $1"
    mkdir -p "$(dirname "$2")"
    tmp="$2.nwr-new"
    cp "$1" "$tmp" || { rm -f "$tmp"; nwr_die "could not copy $1"; }
    mv -f "$tmp" "$2"
}

# nwr_rm_dir DIR — removes the directory and what is in it
nwr_rm_dir() {
    if [ -n "$1" ] && [ -d "$1" ]; then
        rm -rf "$1"
    fi
    return 0
}
