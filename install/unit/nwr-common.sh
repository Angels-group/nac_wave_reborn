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
    if ! mount -o remount,ro "$NWR_ROOT" 2>/dev/null; then
        nwr_say "!! could not put $NWR_ROOT back to read-only; mount -o remount,ro $NWR_ROOT"
    fi
    nwr_rw_enabled=0
}

# ---------------------------------------------------------------------------
# Marked blocks
# ---------------------------------------------------------------------------

# nwr_patched FILE -> 0 when our block's opening mark is in it
nwr_patched() {
    grep -q -- "$NWR_MARK_OPEN" "$1" 2>/dev/null
}

# The permission bits as three octal digits, from ls -l (the NAC has no stat).
nwr_mode_of() {
    ls -ld "$1" 2>/dev/null | awk '{ s = ""
        for (k = 0; k < 3; k++) { d = 0
            for (i = 0; i < 3; i++) { d = d * 2; if (substr($1, 2 + k * 3 + i, 1) != "-") d = d + 1 }
            s = s d }
        print s }'
}

# nwr_block_ok FILE — 0 when every our opening mark has its closing mark,
# in order.  A malformed block is never repaired by guesswork: unpatching
# through a missing closing mark used to drop the rest of the stock file.
nwr_block_ok() {
    awk '
        index($0, ">>> NWR") { if (open) exit 3; open = 1; next }
        index($0, "<<< NWR") { if (!open) exit 3; open = 0; next }
        END { if (open) exit 3 }
    ' "$1" 2>/dev/null
}

# nwr_backup FILE — one copy per file, never overwritten.  The copy is made
# under a temporary name and compared before it is renamed into place, so a
# full disk or interrupted write cannot leave a truncated backup that a later
# run would mistake for a valid one.
nwr_backup() {
    mkdir -p "$NWR_BACKUP_DIR" || {
        nwr_say "!! cannot create backup directory $NWR_BACKUP_DIR"
        return 1
    }
    nwr_bk_name=$(echo "$1" | sed 's|^/||; s|/|_|g')
    nwr_bk="$NWR_BACKUP_DIR/$nwr_bk_name"
    [ -f "$nwr_bk" ] && return 0
    nwr_bk_part="$nwr_bk.part"
    rm -f "$nwr_bk_part"
    if cp -p "$1" "$nwr_bk_part" 2>/dev/null && cmp -s "$1" "$nwr_bk_part"; then
        sync
        if mv -f "$nwr_bk_part" "$nwr_bk"; then
            sync
            return 0
        fi
    fi
    rm -f "$nwr_bk_part"
    nwr_say "!! could not save a backup of $1 in $NWR_BACKUP_DIR"
    return 1
}

# nwr_insert FILE ANCHOR_REGEX BLOCK_FILE
# Inserts the block (which carries its own marks) after the first line matching
# the anchor. Does nothing when the file is already patched.
nwr_insert() {
    nwr_in_file=$1
    nwr_in_anchor=$2
    nwr_in_block=$3
    [ -f "$nwr_in_file" ] || nwr_die "not found: $nwr_in_file"
    [ -f "$nwr_in_block" ] || nwr_die "block not found: $nwr_in_block"
    if grep -q -e "$NWR_MARK_OPEN" -e "$NWR_MARK_CLOSE" "$nwr_in_file" 2>/dev/null; then
        nwr_block_ok "$nwr_in_file" || nwr_die "malformed NWR block in $nwr_in_file; left untouched"
    fi
    # One file can carry more than one of our blocks (two different screens
    # share INTERNET_0006), so "already there" is about this block, not about
    # the file: the block's own first line is what is looked for.
    nwr_in_mark=$(head -n 1 "$nwr_in_block")
    if [ -n "$nwr_in_mark" ] && grep -qF -- "$nwr_in_mark" "$nwr_in_file" 2>/dev/null; then
        nwr_say "already there: $(basename "$nwr_in_block") in $nwr_in_file"
        return 0
    fi
    nwr_backup "$nwr_in_file" || nwr_die "the backup of $nwr_in_file could not be saved; left untouched"
    nwr_rw
    nwr_in_mode=$(nwr_mode_of "$nwr_in_file")
    nwr_in_tmp=$nwr_in_file.nwr-new
    rm -f "$nwr_in_tmp"
    cp -p "$nwr_in_file" "$nwr_in_tmp" || { rm -f "$nwr_in_tmp"; nwr_die "could not copy $nwr_in_file"; }
    chmod u+w "$nwr_in_tmp" 2>/dev/null || true
    if ! awk -v anchor="$nwr_in_anchor" -v block="$nwr_in_block" '
        { print }
        !done && $0 ~ anchor {
            done = 1
            while ((getline line < block) > 0) print line
            close(block)
        }
        END { if (!done) exit 3 }
    ' "$nwr_in_file" > "$nwr_in_tmp"; then
        rm -f "$nwr_in_tmp"
        nwr_die "the anchor was not found in $nwr_in_file"
    fi
    if ! nwr_block_ok "$nwr_in_tmp"; then
        rm -f "$nwr_in_tmp"
        nwr_die "the patched copy of $nwr_in_file has malformed marks; left untouched"
    fi
    [ -n "$nwr_in_mode" ] && chmod "$nwr_in_mode" "$nwr_in_tmp" 2>/dev/null
    sync
    if ! mv -f "$nwr_in_tmp" "$nwr_in_file"; then
        rm -f "$nwr_in_tmp"
        nwr_die "could not replace $nwr_in_file"
    fi
    nwr_say "patched: $nwr_in_file"
}

# nwr_unpatch FILE — removes our block and the marks, nothing else
nwr_unpatch() {
    nwr_un_file=$1
    [ -f "$nwr_un_file" ] || return 0
    nwr_patched "$nwr_un_file" || {
        # A stray closing mark with no opening one is still a malformed block.
        if grep -q -- "$NWR_MARK_CLOSE" "$nwr_un_file" 2>/dev/null; then
            nwr_die "malformed NWR block in $nwr_un_file; left untouched"
        fi
        return 0
    }
    nwr_block_ok "$nwr_un_file" || nwr_die "malformed NWR block in $nwr_un_file; left untouched"
    nwr_rw
    nwr_un_mode=$(nwr_mode_of "$nwr_un_file")
    nwr_un_tmp=$nwr_un_file.nwr-old
    rm -f "$nwr_un_tmp"
    cp -p "$nwr_un_file" "$nwr_un_tmp" || { rm -f "$nwr_un_tmp"; nwr_die "could not copy $nwr_un_file"; }
    chmod u+w "$nwr_un_tmp" 2>/dev/null || true
    if ! awk '
        index($0, ">>> NWR") { skip = 1; next }
        index($0, "<<< NWR") { skip = 0; next }
        skip == 0 { print }
    ' "$nwr_un_file" > "$nwr_un_tmp"; then
        rm -f "$nwr_un_tmp"
        nwr_die "could not build the unpatched copy of $nwr_un_file"
    fi
    [ -n "$nwr_un_mode" ] && chmod "$nwr_un_mode" "$nwr_un_tmp" 2>/dev/null
    sync
    if ! mv -f "$nwr_un_tmp" "$nwr_un_file"; then
        rm -f "$nwr_un_tmp"
        nwr_die "could not replace $nwr_un_file"
    fi
    nwr_say "unpatched: $nwr_un_file"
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
    cmp -s "$1" "$2" 2>/dev/null && return 0
    nwr_cp_tmp="$2.nwr-new"
    rm -f "$nwr_cp_tmp"
    cp "$1" "$nwr_cp_tmp" || { rm -f "$nwr_cp_tmp"; nwr_die "could not copy $1"; }
    if ! cmp -s "$1" "$nwr_cp_tmp"; then
        rm -f "$nwr_cp_tmp"
        nwr_die "the copy of $1 did not match its source"
    fi
    sync
    if ! mv -f "$nwr_cp_tmp" "$2"; then
        rm -f "$nwr_cp_tmp"
        nwr_die "could not replace $2"
    fi
}

# nwr_write_file DST [MODE] — takes the content on standard input, writes a
# sibling temporary, syncs it and renames it over the destination.
nwr_write_file() {
    nwr_wf_dst=$1
    nwr_wf_mode=${2:-644}
    mkdir -p "$(dirname "$nwr_wf_dst")"
    nwr_wf_tmp="$nwr_wf_dst.nwr-new"
    rm -f "$nwr_wf_tmp"
    if cat > "$nwr_wf_tmp"; then
        chmod "$nwr_wf_mode" "$nwr_wf_tmp" 2>/dev/null || true
        sync
        if mv -f "$nwr_wf_tmp" "$nwr_wf_dst"; then
            return 0
        fi
    fi
    rm -f "$nwr_wf_tmp"
    nwr_die "could not write $nwr_wf_dst"
}

# nwr_rm_dir DIR — removes the directory and what is in it
nwr_rm_dir() {
    if [ -n "$1" ] && [ -d "$1" ]; then
        rm -rf "$1"
    fi
    return 0
}
