#!/bin/sh
# ============================================================================
# NacWave Reborn — installer, run on the computer.
#
#     ./install.sh --host root@192.168.1.50
#     ./install.sh --host root@192.168.1.50 --status
#     ./install.sh --host root@192.168.1.50 --uninstall
#
# The unit is expected to be reachable over SSH with root (a rooted NAC with the
# usual telnet/SSH from the rooting tool). Nothing is written on the unit before
# the firmware has been recognised: a version is known by its own files, not by
# its name (install/firmware.conf holds the one this tool is written for and the
# MD5 of four stock files), and an unrecognised unit is left alone unless
# --force is passed.
#
# What it does, in order:
#   1. connects, reads the firmware version and checks the markers
#   2. shows the features that can be installed (the core is always in; all of
#      them are on by default)
#   3. builds what has to be built for the target (the core service, the
#      Start-Stop watcher when chosen, and the CarPlay music feature's library
#      when it is chosen)
#   4. packs the payload and sends it to the unit's /tmp
#   5. runs the unit side, which copies the files, patches the unit's own
#      screens with marked blocks, keeps backups, writes the configuration and
#      starts the service
#   6. reports what is installed and what is switched on
#
# The unit side is /tmp/nwr-install/unit/apply.sh; it can also be run by hand
# over SSH. Everything the installation leaves behind lives in /opt/nac_wave
# (persistent) and in the unit's own UI data, with a backup of every stock file
# it touches.
#
# Options:
#   --host HOST        root@UNIT (or NWR_HOST); required unless NWR_HOST is set
#   --features LIST    space separated, e.g. "carplay-status-bar startstop-disable"
#   --all / --none     no menu: every stable feature / nothing (beta features
#                      are not in --all; use --beta or --features to opt in)
#   --beta             add the beta features to the chosen set
#   --force            install even when the firmware is not recognised
#   --yes              never ask: install what is missing, and go ahead
#   --no-toolchain     never install anything on this computer
#   --no-build         use the binaries already in build/ (no cross build)
#   --status           report only, change nothing
#   --uninstall        remove everything this tool installed
#   --reboot           reboot the unit at the end
#   --dry-run          say what would be done (needs no unit)
# ============================================================================

set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/install/firmware.conf"

NWR_HOST=${NWR_HOST:-}
NWR_FEATURES=""
NWR_FEATURES_SET=0
NWR_MODE=install
NWR_FORCE=0
NWR_ASSUME_YES=0
NWR_TOOLCHAIN=1
NWR_BUILD=1
NWR_REBOOT=0
NWR_DRY=0
NWR_BETA=0

CORE=core
KNOWN_FEATURES="carplay-status-bar startstop-disable comfort-warmup carplay-music-info cluster-nav-mirror carplay-cluster-video carplay-wireless"
DEFAULT_FEATURES="carplay-status-bar startstop-disable comfort-warmup carplay-music-info cluster-nav-mirror carplay-cluster-video"
BETA_FEATURES="carplay-wireless"

say() { echo "[NWR] $*"; }
die() { echo "[NWR] ERROR: $*" >&2; exit 1; }
banner() { echo; echo "=== $* ==="; }

usage() {
    sed -n '2,45p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) NWR_HOST=$2; shift 2 ;;
        --features) NWR_FEATURES=$2; NWR_FEATURES_SET=1; shift 2 ;;
        --all) NWR_FEATURES=$DEFAULT_FEATURES; NWR_FEATURES_SET=1; shift ;;
        --none) NWR_FEATURES=""; NWR_FEATURES_SET=1; shift ;;
        --beta) NWR_BETA=1; shift ;;
        --force) NWR_FORCE=1; shift ;;
        --yes) NWR_ASSUME_YES=1; shift ;;
        --no-toolchain) NWR_TOOLCHAIN=0; shift ;;
        --no-build) NWR_BUILD=0; shift ;;
        --status) NWR_MODE=status; shift ;;
        --uninstall) NWR_MODE=uninstall; shift ;;
        --reboot) NWR_REBOOT=1; shift ;;
        --dry-run) NWR_DRY=1; shift ;;
        -h|--help) usage ;;
        *) die "unknown option $1 (try --help)" ;;
    esac
done

if [ "$NWR_BETA" = 1 ]; then
    for f in $BETA_FEATURES; do
        case " $NWR_FEATURES " in
            *" $f "*) ;;
            *) NWR_FEATURES="$NWR_FEATURES $f" ;;
        esac
    done
fi
[ -n "$NWR_HOST" ] || [ "$NWR_DRY" = 1 ] || die "no unit: pass --host root@UNIT or set NWR_HOST"
[ -f "$HERE/install/unit/apply.sh" ] || die "install/ payload missing next to install.sh"

# ---------------------------------------------------------------------------
# Talking to the unit
# ---------------------------------------------------------------------------

SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=10 -o StrictHostKeyChecking=no"

run() { # command... — runs on the unit
    # shellcheck disable=SC2086
    ssh $SSH_OPTS "$NWR_HOST" "$@"
}

target() { # PATH — a unit path that must exist
    run "[ -e '$1' ] && echo yes || echo no" | grep -q yes
}

# ---------------------------------------------------------------------------
# 1. The unit and its firmware
# ---------------------------------------------------------------------------

banner "unit"
if [ "$NWR_DRY" = 1 ]; then
    say "dry run: no unit is contacted"
else
    say "connecting to $NWR_HOST ..."
    run "echo connected" >/dev/null 2>&1 || die "cannot reach $NWR_HOST over SSH"
    say "connected"
fi

# What the unit side needs. Checked before anything else, so that a missing
# tool is reported as itself and not as a firmware that does not match.
unit_prereq() {
    [ "$NWR_DRY" = 1 ] && return 0
    missing=$(run "for t in md5sum tar awk sed grep mount sync which; do which \$t >/dev/null 2>&1 || echo \$t; done" || true)
    missing=$(printf '%s\n' $missing | tr '\n' ' ')
    if [ -n "$missing" ]; then
        say "the unit is missing: $missing"
        case " $missing " in
            *" md5sum "*|*" tar "*|*" awk "*|*" sed "*)
                die "the installation cannot run on this unit without these" ;;
        esac
    else
        say "the unit has everything the installation needs"
    fi
}

firmware_check() {
    if [ "$NWR_DRY" = 1 ]; then
        say "dry run: firmware not checked (it would have to be $NWR_FW_VERSION)"
        return 0
    fi
    say "reading the unit's firmware ..."
    version=$(run "sed -n 's/^VERSION_ID=\"\{0,1\}\([^\"]*\)\"\{0,1\}$/\1/p' /etc/os-release | head -n 1" || true)
    say "unit reports: ${version:-unknown}"

    missing=0
    for marker in $(printf '%s\n' "$NWR_FW_MARKERS" | grep -v '^[[:space:]]*$'); do
        want=${marker%% *}
        path=${marker#* }
        got=$(run "md5sum '$path' 2>/dev/null | cut -d' ' -f1" || true)
        if [ "$got" = "$want" ]; then
            say "ok   $path"
        else
            say "MISMATCH $path (want $want, have ${got:-none})"
            missing=$((missing + 1))
        fi
    done

    if [ "$missing" = 0 ]; then
        say "firmware recognised: $NWR_FW_VERSION"
        return 0
    fi

    case "$version" in
        *"$NWR_FW_NAME_MATCH"*) say "the version name matches $NWR_FW_VERSION, but $missing marker file(s) do not" ;;
        *) say "this is not $NWR_FW_VERSION" ;;
    esac
    if [ "$NWR_MODE" != install ]; then
        say "warning: the firmware is not recognised; $NWR_MODE only reports or removes files and changes no stock screen"
        return 0
    fi
    if [ "$NWR_FORCE" = 1 ]; then
        say "--force: installing anyway"
        return 0
    fi
    die "this firmware is not recognised; nothing was changed. Use --force to install anyway"
}

banner "the unit's own tools"
unit_prereq

banner "firmware"
firmware_check

# ---------------------------------------------------------------------------
# 2. What to install
# ---------------------------------------------------------------------------

feature_title() {
    case "$1" in
        carplay-status-bar) echo "our status bar on the CarPlay screen (climate controls, clock)" ;;
        startstop-disable) echo "Auto disable Start-Stop whenever the car re-enables it" ;;
        comfort-warmup) echo "Comfort warm-up: keep the cabin from blowing cold air while the engine warms" ;;
        carplay-music-info) echo "the track title/album/artist on the cluster  [library only: nothing calls it yet]" ;;
        cluster-nav-mirror) echo "the phone's turn-by-turn on the cluster  [two libraries, switched on; never tried on a unit]" ;;
        carplay-cluster-video) echo "the iPhone's CarPlay map picture on the cluster  [hook + decoder + overlay; never tried on a unit]" ;;
        carplay-wireless) echo "CarPlay without a cable over the NAC's own Wi-Fi hotspot  [beta; off by default; never tried on a unit]" ;;
        *) echo "$1" ;;
    esac
}

menu() {
    # stable features start switched on; beta features are listed but off
    chosen=$DEFAULT_FEATURES
    if [ -t 0 ] && [ -t 1 ]; then
        say "the core is always installed: without it nothing else works."
        say "toggle with the number, Enter installs:"
        while :; do
            n=0
            for f in $KNOWN_FEATURES; do
                n=$((n + 1))
                mark=" "
                case " $chosen " in *" $f "*) mark="x" ;; esac
                printf '  %d) [%s] %-22s %s\n' "$n" "$mark" "$f" "$(feature_title "$f")"
            done
            printf 'Enter = install, or a number to toggle: '
            read -r answer || answer=""
            [ -n "$answer" ] || break
            pick=""
            i=0
            for f in $KNOWN_FEATURES; do
                i=$((i + 1))
                [ "$i" = "$answer" ] && pick=$f
            done
            [ -n "$pick" ] || { say "no such number"; continue; }
            kept=""
            for x in $chosen; do
                [ "$x" = "$pick" ] || kept="$kept $x"
            done
            case " $chosen " in
                *" $pick "*) chosen=$kept ;;
                *) chosen="$chosen $pick" ;;
            esac
        done
    fi
    # normalise the spaces
    NWR_FEATURES=$(printf '%s\n' $chosen | tr '\n' ' ' | sed 's/^ //; s/ $//')
}

banner "features"
case "$NWR_MODE" in
    status|uninstall)
        say "$NWR_MODE: no menu"
        NWR_FEATURES=$DEFAULT_FEATURES
        ;;
    *)
        if [ "$NWR_FEATURES_SET" = 1 ]; then
            say "chosen on the command line: ${NWR_FEATURES:-none}"
        else
            menu
            say "chosen: ${NWR_FEATURES:-none}"
        fi
        ;;
esac

for f in $NWR_FEATURES; do
    case " $KNOWN_FEATURES " in *" $f "*) ;; *) die "unknown feature: $f" ;; esac
done

if [ "$NWR_MODE" = install ] && [ -z "$NWR_FEATURES" ]; then
    say "no feature chosen; the core alone will be installed"
fi

# ---------------------------------------------------------------------------
# 3. Building what the target needs
# ---------------------------------------------------------------------------

banner "build"
BUILD_DIR=$HERE/build
mkdir -p "$BUILD_DIR"

need_startstop() {
    for f in $NWR_FEATURES; do
        [ "$f" = startstop-disable ] && return 0
    done
    return 1
}

need_warmup() {
    for f in $NWR_FEATURES; do
        [ "$f" = comfort-warmup ] && return 0
    done
    return 1
}

need_cluster_nav() {
    for f in $NWR_FEATURES; do
        [ "$f" = cluster-nav-mirror ] && return 0
    done
    return 1
}

need_music_info() {
    for f in $NWR_FEATURES; do
        [ "$f" = carplay-music-info ] && return 0
    done
    return 1
}

need_carplay_video() {
    for f in $NWR_FEATURES; do
        [ "$f" = carplay-cluster-video ] && return 0
    done
    return 1
}

need_carplay_wireless() {
    for f in $NWR_FEATURES; do
        [ "$f" = carplay-wireless ] && return 0
    done
    return 1
}

# Everything the build needs, on this computer. Missing pieces are installed
# here rather than reported, so that a first run does not stop half way.
missing_tools() {
    for tool in ssh tar gzip zig pkg-config; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            echo "$tool"
        fi
    done
    if command -v pkg-config >/dev/null 2>&1 && ! pkg-config --exists gio-2.0 2>/dev/null; then
        echo "glib-headers"
    fi
}

install_tools() {
    if [ "$(uname -s)" = Darwin ]; then
        if command -v brew >/dev/null 2>&1; then
            brew install zig pkgconf glib
        else
            say "Homebrew is not installed. Get it from https://brew.sh, then run:"
            say "  brew install zig pkgconf glib"
            return 1
        fi
    elif command -v apt-get >/dev/null 2>&1; then
        sudo apt-get update && sudo apt-get install -y pkg-config libglib2.0-dev zig
    elif command -v dnf >/dev/null 2>&1; then
        sudo dnf install -y pkgconf-pkg-config glib2-devel zig
    elif command -v pacman >/dev/null 2>&1; then
        sudo pacman -S --needed --noconfirm pkgconf glib2 zig
    else
        say "no package manager found: install zig, pkg-config and the glib"
        say "development headers by hand (see BUILDING.md)"
        return 1
    fi
}

toolchain() {
    if [ "$NWR_TOOLCHAIN" = 0 ]; then
        say "toolchain: left alone (--no-toolchain)"
        return 0
    fi
    missing=$(missing_tools | tr '\n' ' ')
    if [ -z "$missing" ]; then
        say "toolchain: ssh, tar, gzip, zig, pkg-config and the glib headers are all here"
        return 0
    fi
    say "missing on this computer: $missing"
    if [ "$NWR_DRY" = 1 ]; then
        say "dry run: they would be installed"
        return 0
    fi
    if [ "$NWR_ASSUME_YES" != 1 ]; then
        printf '[NWR] install them now? [Y/n] '
        read -r answer || answer=""
        case "$answer" in
            [nN]*) die "the build needs them; install them and run this again" ;;
        esac
    fi
    install_tools || die "could not install them (see the lines above)"
    missing=$(missing_tools | tr '\n' ' ')
    [ -z "$missing" ] || die "still missing: $missing"
    say "toolchain: ready"
}

# The check runs even in a dry run: it says what this computer would need.
if [ "$NWR_MODE" = install ]; then
    toolchain
fi

if [ "$NWR_DRY" = 1 ] || [ "$NWR_BUILD" = 0 ] || [ "$NWR_MODE" != install ]; then
    say "skipping the build"
else

    # The linker wants the target's own glib and gio. Pull them from the unit
    # once and keep them here (build/ is not committed).
    LIBS=$BUILD_DIR/arm_libs
    if [ ! -f "$LIBS/libglib-2.0.so" ] || [ ! -f "$LIBS/libgio-2.0.so" ]; then
        say "copying the unit's glib and gio for the link ..."
        mkdir -p "$LIBS"
        for lib in libglib-2.0.so.0 libgobject-2.0.so.0 libgmodule-2.0.so.0 libgio-2.0.so.0; do
            base=$(echo "$lib" | sed 's/\.so\..*/.so/')
            run "cat /usr/lib/$lib" > "$LIBS/$base" 2>/dev/null || die "cannot read /usr/lib/$lib on the unit"
        done
        say "kept in $LIBS"
    fi

    if need_carplay_video; then
        for lib in libvpu.so.4 libEGL.so.1 libGLESv2.so.2; do
            base=$(echo "$lib" | sed 's/\.so\..*/.so/')
            if [ ! -f "$LIBS/$base" ]; then
                say "copying the unit's $lib for the link ..."
                run "cat /usr/lib/$lib" > "$LIBS/$base" 2>/dev/null || die "cannot read /usr/lib/$lib on the unit"
            fi
        done
    fi

    CFLAGS_TARGET="-target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2"
    GLIB_CFLAGS=$(pkg-config --cflags gio-2.0)

    # The core service is always built: the core is installed regardless of
    # which features are chosen, because it owns the page and both switches.
    say "building the core service ..."
    # shellcheck disable=SC2086
    zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/nacwavereborn-core/src/service/nwr_state.c" \
        -o "$BUILD_DIR/nwr_state.o"
    zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/nacwavereborn-core/src/service/nwr_core_service.c" \
        -o "$BUILD_DIR/nwr_core_service.o"
    zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s \
        "$BUILD_DIR/nwr_state.o" "$BUILD_DIR/nwr_core_service.o" \
        -L"$LIBS" -lgio-2.0 -lgobject-2.0 -lglib-2.0 \
        -o "$BUILD_DIR/nwr_core_service"
    say "built $BUILD_DIR/nwr_core_service"

    if need_startstop; then
        say "building the Start-Stop watcher ..."
        # shellcheck disable=SC2086
        zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/startstop-disable/src/service/nwr_startstop_logic.c" \
            -o "$BUILD_DIR/nwr_startstop_logic.o"
        # shellcheck disable=SC2086
        zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/startstop-disable/src/service/nwr_startstop_service.c" \
            -o "$BUILD_DIR/nwr_startstop_service.o"
        zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s \
            "$BUILD_DIR/nwr_state.o" "$BUILD_DIR/nwr_startstop_logic.o" \
            "$BUILD_DIR/nwr_startstop_service.o" \
            -L"$LIBS" -lgio-2.0 -lgobject-2.0 -lglib-2.0 \
            -o "$BUILD_DIR/nwr_startstop_service"
        say "built $BUILD_DIR/nwr_startstop_service"
    fi

    if need_warmup; then
        say "building the Comfort warm-up watcher ..."
        # shellcheck disable=SC2086
        zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/comfort-warmup/src/service/nwr_warmup_logic.c" \
            -o "$BUILD_DIR/nwr_warmup_logic.o"
        # shellcheck disable=SC2086
        zig cc $CFLAGS_TARGET $GLIB_CFLAGS -c "$HERE/features/comfort-warmup/src/service/nwr_warmup_service.c" \
            -o "$BUILD_DIR/nwr_warmup_service.o"
        zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s \
            "$BUILD_DIR/nwr_state.o" "$BUILD_DIR/nwr_warmup_logic.o" \
            "$BUILD_DIR/nwr_warmup_service.o" \
            -L"$LIBS" -lgio-2.0 -lgobject-2.0 -lglib-2.0 \
            -o "$BUILD_DIR/nwr_warmup_service"
        say "built $BUILD_DIR/nwr_warmup_service"
    fi

    if need_cluster_nav; then
        say "building the cluster navigation observer ..."
        # shellcheck disable=SC2086
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
            $GLIB_CFLAGS \
            "$HERE/features/cluster-nav-mirror/src/cluster_nav_mirror.cpp" \
            "$HERE/features/cluster-nav-mirror/src/iap2_route_guidance.cpp" \
            -L"$LIBS" -lglib-2.0 \
            -o "$BUILD_DIR/cluster_nav_mirror.so"
        say "built $BUILD_DIR/cluster_nav_mirror.so"

        say "building the iAP2 session tap ..."
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
            "$HERE/features/cluster-nav-mirror/src/iap2_tap.cpp" \
            "$HERE/features/cluster-nav-mirror/src/iap2_link.cpp" \
            "$HERE/features/cluster-nav-mirror/src/iap2_route_guidance.cpp" \
            -o "$BUILD_DIR/nwr_iap2_tap.so"
        say "built $BUILD_DIR/nwr_iap2_tap.so"
    fi

    if need_music_info; then
        say "building the CarPlay music feature ..."
        # shellcheck disable=SC2086
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -O2 \
            $GLIB_CFLAGS -I"$HERE/features/carplay-music-info/src" \
            -c "$HERE/features/carplay-music-info/src/cluster_media_export.cpp" \
            -o "$BUILD_DIR/cluster_media_export.o"
        # shellcheck disable=SC2086
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -O2 \
            $GLIB_CFLAGS -I"$HERE/features/carplay-music-info/src" \
            -c "$HERE/features/carplay-music-info/src/export_service_client.cpp" \
            -o "$BUILD_DIR/export_service_client.o"
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -shared -O2 -s \
            "$BUILD_DIR/cluster_media_export.o" "$BUILD_DIR/export_service_client.o" \
            -L"$LIBS" -lgio-2.0 -lgobject-2.0 -lglib-2.0 \
            -o "$BUILD_DIR/carplay_music_info.so"
        say "built $BUILD_DIR/carplay_music_info.so"
    fi

    if need_carplay_video; then
        say "building the CarPlay cluster video session hook ..."
        zig cc $CFLAGS_TARGET -marm -fPIC -shared -O2 -s \
            -I"$HERE/features/carplay-cluster-video/src/carplay" \
            -I"$HERE/features/carplay-cluster-video/src/session" \
            "$HERE"/features/carplay-cluster-video/src/carplay/*.c \
            "$HERE"/features/carplay-cluster-video/src/session/*.c \
            -lpthread -ldl \
            -o "$BUILD_DIR/nwr_carplay_cluster_hook.so"
        say "built $BUILD_DIR/nwr_carplay_cluster_hook.so"

        say "building the CarPlay cluster video decoder daemon ..."
        zig cc $CFLAGS_TARGET -marm -O2 -s \
            -I"$HERE/third_party/imx-vpu" \
            "$HERE/features/carplay-cluster-video/src/decoder/vpu_decoder.c" \
            "$HERE/features/carplay-cluster-video/src/decoder/decoder_daemon.c" \
            -L"$LIBS" -lvpu -lpthread \
            -o "$BUILD_DIR/nwr_carplay_cluster_decoder"
        say "built $BUILD_DIR/nwr_carplay_cluster_decoder"

        say "building the cluster output interposer ..."
        zig cc $CFLAGS_TARGET -marm -O2 -s -fPIC -shared \
            -I"$HERE/third_party/khronos" \
            -I"$HERE/features/carplay-cluster-video/src/cluster_output" \
            "$HERE/features/carplay-cluster-video/src/cluster_output/egl_hook.c" \
            "$HERE/features/carplay-cluster-video/src/cluster_output/gles_nv12.c" \
            "$HERE/features/carplay-cluster-video/src/cluster_output/frames_client.c" \
            -L"$LIBS" -lEGL -lGLESv2 -lpthread -ldl \
            -o "$BUILD_DIR/cluster_output.so"
        say "built $BUILD_DIR/cluster_output.so"
    fi

    if need_carplay_wireless; then
        say "building the wireless CarPlay option hook ..."
        zig cc $CFLAGS_TARGET -marm -fPIC -shared -O2 -s \
            -I"$HERE/features/carplay-wireless/src/dipo" \
            "$HERE/features/carplay-wireless/src/dipo/nwr_carplay_wireless_dipo.c" \
            -ldl -o "$BUILD_DIR/nwr_carplay_wireless_dipo.so"
        say "built $BUILD_DIR/nwr_carplay_wireless_dipo.so"

        say "building the wireless CarPlay iAP2 hook ..."
        zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
            -I"$HERE/features/carplay-wireless/src/cpw" \
            "$HERE/features/carplay-wireless/src/cpw/nwr_carplay_wireless_cpw.cpp" \
            "$HERE/features/carplay-wireless/src/cpw/iap2_wireless.cpp" \
            -ldl -lpthread -o "$BUILD_DIR/nwr_carplay_wireless_cpw.so"
        say "built $BUILD_DIR/nwr_carplay_wireless_cpw.so"
    fi
fi

# ---------------------------------------------------------------------------
# 4. Packing and sending the payload
# ---------------------------------------------------------------------------

STAGE=$BUILD_DIR/stage
banner "payload"

pack() {
    rm -rf "$STAGE"
    mkdir -p "$STAGE/unit" "$STAGE/qml" "$STAGE/blocks" "$STAGE/assets" "$STAGE/service" "$STAGE/versions"

    cp "$HERE"/install/unit/*.sh "$STAGE/unit/"
    cp "$HERE"/install/firmware.conf "$STAGE/unit/"
    cp "$HERE"/features/carplay-status-bar/src/qml/*.qml "$STAGE/qml/"
    cp "$HERE"/features/nacwavereborn-core/src/qml/*.qml "$STAGE/qml/"
    cp "$HERE"/features/nacwavereborn-core/src/assets/nwr*.png "$STAGE/assets/"
    cp "$HERE"/features/nacwavereborn-core/VERSION "$STAGE/VERSION"
    # One version per feature, for the core page's versions view. The unit side
    # turns the ones that are installed into /opt/nac_wave/config/versions.
    cp "$HERE"/features/nacwavereborn-core/VERSION "$STAGE/versions/nacwavereborn-core"
    cp "$HERE"/features/carplay-status-bar/VERSION "$STAGE/versions/carplay-status-bar"
    cp "$HERE"/features/carplay-music-info/VERSION "$STAGE/versions/carplay-music-info"
    cp "$HERE"/features/startstop-disable/VERSION "$STAGE/versions/startstop-disable"
    cp "$HERE"/features/comfort-warmup/VERSION "$STAGE/versions/comfort-warmup"
    cp "$HERE"/features/cluster-nav-mirror/VERSION "$STAGE/versions/cluster-nav-mirror"
    cp "$HERE"/features/carplay-cluster-video/VERSION "$STAGE/versions/carplay-cluster-video"
    cp "$HERE"/features/carplay-wireless/VERSION "$STAGE/versions/carplay-wireless"
    cp "$HERE"/features/carplay-status-bar/install/statusbar.block.qml "$STAGE/blocks/"
    cp "$HERE"/features/nacwavereborn-core/install/page-overlay.block.qml "$STAGE/blocks/"
    cp "$HERE"/features/nacwavereborn-core/install/entry.block.qml "$STAGE/blocks/"
    cp "$HERE"/features/nacwavereborn-core/src/service/NacWaveRebornService.xml "$STAGE/service/"
    cp "$HERE"/features/startstop-disable/install/nwr-startstop.service "$STAGE/service/"
    cp "$HERE"/features/comfort-warmup/install/nwr-warmup.service "$STAGE/service/"
    cp "$HERE"/features/carplay-cluster-video/install/nwr-carplay-cluster.service "$STAGE/service/"
    cp "$HERE"/features/carplay-wireless/install/nwr-carplay-wireless.service "$STAGE/service/"
    cp "$HERE"/features/carplay-wireless/install/carplay-wireless-run.sh "$STAGE/carplay-wireless-run.sh"

    if [ -f "$BUILD_DIR/nwr_core_service" ]; then
        cp "$BUILD_DIR/nwr_core_service" "$STAGE/service/"
    fi
    if need_startstop && [ -f "$BUILD_DIR/nwr_startstop_service" ]; then
        cp "$BUILD_DIR/nwr_startstop_service" "$STAGE/service/"
    fi
    if need_warmup && [ -f "$BUILD_DIR/nwr_warmup_service" ]; then
        cp "$BUILD_DIR/nwr_warmup_service" "$STAGE/service/"
    fi
    if need_music_info && [ -f "$BUILD_DIR/carplay_music_info.so" ]; then
        cp "$BUILD_DIR/carplay_music_info.so" "$STAGE/lib-carplay_music_info.so"
    fi
    if need_cluster_nav && [ -f "$BUILD_DIR/cluster_nav_mirror.so" ]; then
        cp "$BUILD_DIR/cluster_nav_mirror.so" "$STAGE/cluster_nav_mirror.so"
    fi
    if need_cluster_nav && [ -f "$BUILD_DIR/nwr_iap2_tap.so" ]; then
        cp "$BUILD_DIR/nwr_iap2_tap.so" "$STAGE/nwr_iap2_tap.so"
    fi
    if need_carplay_video && [ -f "$BUILD_DIR/nwr_carplay_cluster_hook.so" ]; then
        cp "$BUILD_DIR/nwr_carplay_cluster_hook.so" "$STAGE/carplay_cluster_hook.so"
    fi
    if need_carplay_video && [ -f "$BUILD_DIR/nwr_carplay_cluster_decoder" ]; then
        cp "$BUILD_DIR/nwr_carplay_cluster_decoder" "$STAGE/service/nwr_carplay_cluster_decoder"
    fi
    if need_carplay_video && [ -f "$BUILD_DIR/cluster_output.so" ]; then
        cp "$BUILD_DIR/cluster_output.so" "$STAGE/cluster_output.so"
    fi
    if need_carplay_wireless && [ -f "$BUILD_DIR/nwr_carplay_wireless_dipo.so" ]; then
        cp "$BUILD_DIR/nwr_carplay_wireless_dipo.so" "$STAGE/nwr_carplay_wireless_dipo.so"
    fi
    if need_carplay_wireless && [ -f "$BUILD_DIR/nwr_carplay_wireless_cpw.so" ]; then
        cp "$BUILD_DIR/nwr_carplay_wireless_cpw.so" "$STAGE/nwr_carplay_wireless_cpw.so"
    fi

    (cd "$STAGE" && tar -cf - .) | gzip -9 > "$BUILD_DIR/payload.tar.gz"
    say "payload: $(wc -c < "$BUILD_DIR/payload.tar.gz" | tr -d ' ') bytes"
}

if [ "$NWR_DRY" = 1 ]; then
    say "dry run: payload not packed"
else
    pack
    say "sending the payload ..."
    gzip -dc < "$BUILD_DIR/payload.tar.gz" | run "rm -rf /tmp/nwr-install.new && mkdir -p /tmp/nwr-install.new && tar -xf - -C /tmp/nwr-install.new && rm -rf /tmp/nwr-install && mv /tmp/nwr-install.new /tmp/nwr-install" \
        || die "cannot upload the payload (the previous /tmp/nwr-install, if any, is untouched)"
    say "sent to /tmp/nwr-install"
fi

# ---------------------------------------------------------------------------
# 5. The unit side
# ---------------------------------------------------------------------------

banner "installing on the unit"

unit_apply() {
    case "$NWR_MODE" in
        install)   run "sh /tmp/nwr-install/unit/apply.sh --features '$NWR_FEATURES'" ;;
        status)    run "sh /tmp/nwr-install/unit/apply.sh --status" ;;
        uninstall) run "sh /tmp/nwr-install/unit/apply.sh --uninstall" ;;
    esac
}

if [ "$NWR_DRY" = 1 ]; then
    say "dry run: the unit side would ${NWR_MODE} ${NWR_FEATURES:-nothing}"
else
    unit_apply || die "the unit side failed (see its output above)"
fi

# ---------------------------------------------------------------------------
# 6. What now
# ---------------------------------------------------------------------------

banner "done"
if [ "$NWR_DRY" != 1 ]; then
    run "sh /tmp/nwr-install/unit/apply.sh --status" || true
fi

case "$NWR_MODE" in
    install)
        say ""
        say "The unit's own screens are patched, so their applications take the"
        say "change when they start again: a reboot is the sure way."
        say "After that: Connected Apps -> NacWave Reborn."
        if [ "$NWR_REBOOT" = 1 ] && [ "$NWR_DRY" != 1 ]; then
            say "rebooting ..."
            # The NAC's reboot finds the system bus only through this variable
            # when the login shell did not read /etc/profile.
            if ! run "sync; DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket reboot"; then
                say "!! the unit did not take the reboot. By hand: sync; systemctl --force reboot"
            fi
        fi
        ;;
esac
