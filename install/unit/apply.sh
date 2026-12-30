#!/bin/sh
# ============================================================================
# NacWave Reborn — the unit side of the installation.
#
# Run as root on the unit; install.sh does it over SSH for you. The payload has
# to be in /tmp/nwr-install (install.sh puts it there).
#
#     sh apply.sh --features "carplay-status-bar startstop-disable"   install / refresh
#     sh apply.sh --status                                             report only
#     sh apply.sh --uninstall                                          remove everything
#
# It is idempotent: running it again refreshes the files and leaves the marks
# where they are. The core is always installed — it is the tool's page and the
# state behind the switches; a feature that is not chosen is simply not patched
# in, and its row never appears on the page.
# ============================================================================

set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/nwr-common.sh"

NWR_MODE=install
NWR_FEATURES=""

while [ $# -gt 0 ]; do
    case "$1" in
        --features) NWR_FEATURES=$2; shift 2 ;;
        --status) NWR_MODE=status; shift ;;
        --uninstall) NWR_MODE=uninstall; shift ;;
        -h|--help) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) nwr_die "unknown option $1" ;;
    esac
done

have_feature() {
    case " $NWR_FEATURES " in
        *" $1 "*) return 0 ;;
    esac
    return 1
}

# ---------------------------------------------------------------------------
# Versions
#
# Every feature carries its own VERSION file in its source directory, and the
# payload keeps one per feature. The unit side turns the ones that are actually
# installed into one file the core page reads, so the page always shows the core
# and the features that are there, each with the version the installation was
# built from. A feature that is not installed is not in the file at all.
# ---------------------------------------------------------------------------

# The version of one feature, from the payload (or "unknown" when it is not
# there, which should not happen for an installed feature).
nwr_version_of() { # NAME
    file=$NWR_PAYLOAD/versions/$1
    if [ -f "$file" ]; then
        tr -d '\r\n' < "$file"
    else
        echo "unknown"
    fi
}

# /opt/nac_wave/config/versions — one line per entry,
# "<key>\t<display name>\t<version>", the core first.
nwr_versions_write() {
    file=$NWR_CONFIG_DIR/versions
    {
        printf 'nwr-core\tNWR Core\t%s\n' "$(nwr_version_of nacwavereborn-core)"
        if have_feature carplay-status-bar; then
            printf 'carplay-status-bar\tCarPlay status bar\t%s\n' \
                "$(nwr_version_of carplay-status-bar)"
        fi
        if have_feature carplay-music-info; then
            printf 'carplay-music-info\tCarPlay music info\t%s\n' \
                "$(nwr_version_of carplay-music-info)"
        fi
        if have_feature startstop-disable; then
            printf 'startstop-disable\tAuto disable Start-Stop\t%s\n' \
                "$(nwr_version_of startstop-disable)"
        fi
        if have_feature comfort-warmup; then
            printf 'comfort-warmup\tComfort warm-up\t%s\n' \
                "$(nwr_version_of comfort-warmup)"
        fi
        if have_feature cluster-nav-mirror; then
            printf 'cluster-nav-mirror\tCluster nav mirror\t%s\n' \
                "$(nwr_version_of cluster-nav-mirror)"
        fi
        if have_feature carplay-cluster-video; then
            printf 'carplay-cluster-video\tCarPlay cluster video\t%s\n' \
                "$(nwr_version_of carplay-cluster-video)"
        fi
        if have_feature carplay-wireless; then
            printf 'carplay-wireless\tCarPlay wireless\t%s\n' \
                "$(nwr_version_of carplay-wireless)"
        fi
    } | nwr_write_file "$file" 644
    nwr_say "versions: $file"
}

# ---------------------------------------------------------------------------
# The entry's icon, in every ambiance of the unit's own universes
#
# The row asks the theme for the icon by its base name and the theme resolves
# the pressed and disabled states from it, so all three states go into the theme
# asset set together — every ambiance, so it does not matter which one is on.
# ---------------------------------------------------------------------------

nwr_icons_install() {
    n=0
    for universe in "$NWR_DATA"/HMIResources/Universes/*; do
        for ambiance in "$universe"/assets/images/ambiance_*; do
            target=$ambiance/PP_secondary
            [ -d "$target" ] || continue
            for state in nwr nwr_click nwr_disable; do
                nwr_copy "$NWR_PAYLOAD/assets/$state.png" "$target/$state.png"
            done
            n=$((n + 1))
        done
    done
    nwr_say "entry icon placed in $n ambiance asset sets"
}

nwr_icons_remove() {
    for universe in "$NWR_DATA"/HMIResources/Universes/*; do
        for ambiance in "$universe"/assets/images/ambiance_*; do
            target=$ambiance/PP_secondary
            [ -d "$target" ] || continue
            rm -f "$target/nwr.png" "$target/nwr_click.png" "$target/nwr_disable.png"
        done
    done
    nwr_say "entry icon removed from the ambiance asset sets"
}

# ---------------------------------------------------------------------------
# The core service
# ---------------------------------------------------------------------------

nwr_service_unit() { echo "$NWR_ROOT/etc/systemd/system/nwr-core.service"; }

# 0 when the service is running, without options the unit's ps may not have
nwr_service_running() {
    if systemctl is-active nwr-core.service >/dev/null 2>&1; then
        return 0
    fi
    ps 2>/dev/null | grep -v grep | grep -q nwr_core_service && return 0
    return 1
}

nwr_service_install() {
    program=$NWR_BIN_DIR/nwr_core_service
    if [ ! -f "$program" ]; then
        nwr_say "the core service was not built; the switches read the configured state only"
        return 0
    fi
    chmod 755 "$program"

    # The descriptor: what lets the platform's own service client find us. The
    # unit keeps its own under /usr/share/ovip/AppFwk, so ours goes there too.
    descriptor=$NWR_ROOT/usr/share/ovip/AppFwk/NacWaveRebornService.xml
    if [ -f "$NWR_PAYLOAD/service/NacWaveRebornService.xml" ]; then
        mkdir -p "$(dirname "$descriptor")"
        nwr_copy "$NWR_PAYLOAD/service/NacWaveRebornService.xml" "$descriptor"
        nwr_say "service descriptor: $descriptor"
    fi

    # A plain boot file, written to the root filesystem's own partition: the
    # running root is read-only with a memory layer over it, so anything written
    # through / is gone at the next boot.
    unit=$(nwr_service_unit)
    mkdir -p "$(dirname "$unit")" "$NWR_ROOT/etc/systemd/system/basic.target.wants"
    nwr_write_file "$unit" 644 <<'EOF'
[Unit]
Description=NacWave Reborn core service (the state the tool's features are switched with)
ConditionPathExists=!/run/prohibit_service_start
DefaultDependencies=no
After=systemd-udevd.service

[Service]
# /opt is mounted by the unit's own early start, possibly after this unit
# starts, so wait for the program instead of checking it once.
ExecStart=/bin/sh -c 'until test -x /opt/nac_wave/bin/nwr_core_service; do usleep 100000; done; exec /opt/nac_wave/bin/nwr_core_service'
Restart=always
RestartSec=3

[Install]
WantedBy=basic.target
EOF
    ln -sf ../nwr-core.service "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-core.service"
    nwr_say "boot file: $unit"

    systemctl daemon-reload 2>/dev/null || true
    if systemctl restart nwr-core.service 2>/dev/null; then
        nwr_say "core service started"
    else
        nwr_say "systemd did not start the service here; it will come up at the next boot,"
        nwr_say "or start it by hand: /opt/nac_wave/bin/nwr_core_service &"
    fi
}

nwr_service_remove() {
    systemctl stop nwr-core.service 2>/dev/null || true
    systemctl disable nwr-core.service 2>/dev/null || true
    rm -f "$(nwr_service_unit)"
    rm -f "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-core.service"
    rm -f "$NWR_ROOT/usr/share/ovip/AppFwk/NacWaveRebornService.xml"
    rm -f "$NWR_BIN_DIR/nwr_core_service"
    systemctl daemon-reload 2>/dev/null || true
    nwr_say "core service removed"
}

# ---------------------------------------------------------------------------
# The Auto disable Start-Stop watcher
# ---------------------------------------------------------------------------

nwr_startstop_unit() { echo "$NWR_ROOT/etc/systemd/system/nwr-startstop.service"; }

nwr_startstop_running() {
    if systemctl is-active nwr-startstop.service >/dev/null 2>&1; then
        return 0
    fi
    ps 2>/dev/null | grep -v grep | grep -q nwr_startstop_service && return 0
    return 1
}

nwr_startstop_install() {
    program=$NWR_BIN_DIR/nwr_startstop_service
    unit_source=$NWR_PAYLOAD/service/nwr-startstop.service
    if [ ! -f "$program" ] || [ ! -f "$unit_source" ]; then
        nwr_say "the Start-Stop watcher was not built; the setting will have no effect"
        nwr_startstop_remove
        return 0
    fi
    chmod 755 "$program"

    unit=$(nwr_startstop_unit)
    mkdir -p "$(dirname "$unit")" "$NWR_ROOT/etc/systemd/system/basic.target.wants"
    nwr_copy "$unit_source" "$unit"
    ln -sf ../nwr-startstop.service "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-startstop.service"
    nwr_say "Start-Stop watcher unit: $unit"

    systemctl daemon-reload 2>/dev/null || true
    if systemctl restart nwr-startstop.service 2>/dev/null; then
        nwr_say "Start-Stop watcher started"
    else
        nwr_say "systemd did not start the watcher here; it will come up at the next boot,"
        nwr_say "or start it by hand: /opt/nac_wave/bin/nwr_startstop_service &"
    fi
}

nwr_startstop_remove() {
    had=0
    [ -f "$(nwr_startstop_unit)" ] && had=1
    [ -f "$NWR_BIN_DIR/nwr_startstop_service" ] && had=1
    systemctl stop nwr-startstop.service 2>/dev/null || true
    systemctl disable nwr-startstop.service 2>/dev/null || true
    rm -f "$(nwr_startstop_unit)"
    rm -f "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-startstop.service"
    rm -f "$NWR_BIN_DIR/nwr_startstop_service"
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "Start-Stop watcher removed"
    fi
    return 0
}

# ---------------------------------------------------------------------------
# The Comfort warm-up watcher
# ---------------------------------------------------------------------------

nwr_warmup_unit() { echo "$NWR_ROOT/etc/systemd/system/nwr-warmup.service"; }

nwr_warmup_running() {
    if systemctl is-active nwr-warmup.service >/dev/null 2>&1; then
        return 0
    fi
    ps 2>/dev/null | grep -v grep | grep -q nwr_warmup_service && return 0
    return 1
}

nwr_warmup_install() {
    program=$NWR_BIN_DIR/nwr_warmup_service
    unit_source=$NWR_PAYLOAD/service/nwr-warmup.service
    if [ ! -f "$program" ] || [ ! -f "$unit_source" ]; then
        nwr_say "the Comfort warm-up watcher was not built; the setting will have no effect"
        nwr_warmup_remove
        return 0
    fi
    chmod 755 "$program"

    unit=$(nwr_warmup_unit)
    mkdir -p "$(dirname "$unit")" "$NWR_ROOT/etc/systemd/system/basic.target.wants"
    nwr_copy "$unit_source" "$unit"
    ln -sf ../nwr-warmup.service "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-warmup.service"
    nwr_say "Comfort warm-up watcher unit: $unit"

    systemctl daemon-reload 2>/dev/null || true
    if systemctl restart nwr-warmup.service 2>/dev/null; then
        nwr_say "Comfort warm-up watcher started"
    else
        nwr_say "systemd did not start the watcher here; it will come up at the next boot,"
        nwr_say "or start it by hand: /opt/nac_wave/bin/nwr_warmup_service &"
    fi
}

nwr_warmup_remove() {
    had=0
    [ -f "$(nwr_warmup_unit)" ] && had=1
    [ -f "$NWR_BIN_DIR/nwr_warmup_service" ] && had=1
    systemctl stop nwr-warmup.service 2>/dev/null || true
    systemctl disable nwr-warmup.service 2>/dev/null || true
    rm -f "$(nwr_warmup_unit)"
    rm -f "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-warmup.service"
    rm -f "$NWR_BIN_DIR/nwr_warmup_service"
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "Comfort warm-up watcher removed"
    fi
    return 0
}

# ---------------------------------------------------------------------------
# The cluster navigation observer (an LD_PRELOAD into the navigation app)
#
# The library observes the navigation app's own calls and keeps a copy of the
# phone's turn-by-turn guidance; it changes nothing unless the app is started
# with CLUSTER_NAV_MIRROR_APPLY=1. It is loaded through a drop-in for the
# unit's own navapp.service, so the stock unit file is never touched and only
# our own file has to be removed again.
# ---------------------------------------------------------------------------

nwr_cluster_nav_lib() { echo "$NWR_LIB_DIR/cluster_nav_mirror.so"; }

nwr_cluster_nav_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf"
}

# The session tap: the library that watches the USB link in the process that
# owns the accessory session. That process is a child of the multimedia
# service, so the environment of a drop-in for mms.service reaches it.
nwr_iap2_tap_lib() { echo "$NWR_LIB_DIR/nwr_iap2_tap.so"; }

nwr_iap2_tap_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf"
}

nwr_iap2_tap_install() {
    lib=$(nwr_iap2_tap_lib)
    if [ ! -f "$lib" ]; then
        nwr_say "the iAP2 session tap was not built"
        nwr_iap2_tap_remove
        return 0
    fi
    dropin=$(nwr_iap2_tap_dropin)
    mkdir -p "$(dirname "$dropin")"
    preload=/opt/nac_wave/lib/nwr_iap2_tap.so
    if have_feature carplay-wireless && [ -f "$NWR_PAYLOAD/nwr_carplay_wireless_cpw.so" ]; then
        preload=$preload:/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so
    fi
    nwr_write_file "$dropin" 644 <<EOF
# NacWave Reborn — the iAP2 session tap.
#
# The multimedia service starts the process that owns the accessory session,
# the USB link to the phone, and the child inherits this environment, so the
# library is loaded there. It watches the link and hands the phone's Route
# Guidance to the navigation process, which owns the cluster's maneuver
# widget.
#
# NOTHING HERE HAS BEEN TRIED ON A CAR AND IT MAY NOT WORK. This switch is
# the one step that changes what the car tells the phone: the library adds a
# route-guidance component to the accessory identification and sends the
# subscription that makes the phone start sending guidance. That is the only
# way to get it at all on this firmware — the stock stack never asks for it —
# but it can only be judged on the vehicle. See "Trying it on a car" in
# install/README.md for what to look at if nothing shows up.
#
# It never adds a link packet, so the session's own sequence numbers are not
# disturbed; remove this file (and the library in /opt/nac_wave/lib) to take
# it back out, or drop the second Environment= line to go back to watching
# only. The stock unit files and the unit's own drop-ins are never touched.
[Service]
Environment=LD_PRELOAD=$preload
Environment=CLUSTER_NAV_MIRROR_UPSTREAM=1
EOF
    nwr_say "iAP2 session tap: $lib"
    nwr_say "loaded into the multimedia service's session process through $dropin"
    systemctl daemon-reload 2>/dev/null || true
}

nwr_iap2_tap_remove() {
    had=0
    [ -f "$(nwr_iap2_tap_dropin)" ] && had=1
    [ -f "$(nwr_iap2_tap_lib)" ] && had=1
    # Only our own drop-in goes: mms.service.d holds the stock
    # ovip-plugin-std.conf and restrict.conf and must keep them.
    rm -f "$(nwr_iap2_tap_dropin)"
    rm -f "$(nwr_iap2_tap_lib)"
    if command -v nwr_carplay_wireless_mms_fallback_refresh >/dev/null 2>&1; then
        nwr_carplay_wireless_mms_fallback_refresh
    fi
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "iAP2 session tap removed"
    fi
    return 0
}

nwr_cluster_nav_install() {
    lib=$(nwr_cluster_nav_lib)
    if [ ! -f "$lib" ]; then
        nwr_say "the cluster navigation observer was not built"
        nwr_cluster_nav_remove
        return 0
    fi
    dropin=$(nwr_cluster_nav_dropin)
    mkdir -p "$(dirname "$dropin")"
    nwr_write_file "$dropin" 644 <<'EOF'
# NacWave Reborn — the cluster navigation observer.
#
# Loaded into the navigation application by the dynamic linker, so the library
# sees the app's own calls and can keep a copy of the phone's turn-by-turn
# guidance. It receives the phone's Route Guidance from the session tap and,
# with the switch below, lets it drive the cluster's maneuver widget.
#
# NOTHING HERE HAS BEEN TRIED ON A CAR AND IT MAY NOT WORK. Whether the phone
# sends Route Guidance at all, and whether its session accepts what the tap
# adds, can only be settled on the vehicle — see "Trying it on a car" in
# install/README.md for what to look at if nothing shows up.
#
# This library only ever observes unless CLUSTER_NAV_MIRROR_APPLY=1 is set,
# and neither the stock unit file nor the unit's own drop-ins are touched:
# remove this file (and the library in /opt/nac_wave/lib) to take it back out.
#
# CLUSTER_NAV_MIRROR_APPLY_LANES=1 would drive the lane strip as well. It is
# left off because two of its rows (the U-turns) rest on one inferred step in
# the stock lane tables.
[Service]
Environment=LD_PRELOAD=/opt/nac_wave/lib/cluster_nav_mirror.so
Environment=CLUSTER_NAV_MIRROR_APPLY=1
EOF
    nwr_say "cluster navigation observer: $lib"
    nwr_say "loaded by the navigation app through $dropin"
    systemctl daemon-reload 2>/dev/null || true
    nwr_iap2_tap_install
}

nwr_cluster_nav_remove() {
    had=0
    [ -f "$(nwr_cluster_nav_dropin)" ] && had=1
    [ -f "$(nwr_cluster_nav_lib)" ] && had=1
    # Only our own drop-in goes: the unit's navapp.service.d directory holds
    # the stock restrict.conf and must stay.
    rm -f "$(nwr_cluster_nav_dropin)"
    rm -f "$(nwr_cluster_nav_lib)"
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "cluster navigation observer removed"
    fi
    nwr_iap2_tap_remove
    return 0
}

# ---------------------------------------------------------------------------
# CarPlay cluster video (session hook + decoder daemon + cluster overlay)
#
# Three pieces, all installed together when the feature is chosen:
#   - nwr_carplay_cluster_hook.so loaded into oip-pi-dipo.service: answers the
#     phone's /info and /setup with a second display and stream 111, captures
#     the session AES key from the stock receiver and decrypts the stream
#   - nwr_carplay_cluster_decoder (a unit): turns Annex-B H.264 into NV12 on
#     the hardware VPU and publishes frames on a Unix socket
#   - cluster_output.so loaded into navapp.service: draws those frames on the
#     cluster EGL surface through eglSwapBuffers
#
# Nothing here has been tried on a car. The key-capture scanner and wire proxy
# are written not to touch anything if the stock CarPlay library differs from
# what they expect; see features/carplay-cluster-video/README.md.
# ---------------------------------------------------------------------------

nwr_carplay_video_hook_lib() { echo "$NWR_LIB_DIR/nwr_carplay_cluster_hook.so"; }
nwr_carplay_video_output_lib() { echo "$NWR_LIB_DIR/cluster_output.so"; }
nwr_carplay_video_decoder_bin() { echo "$NWR_BIN_DIR/nwr_carplay_cluster_decoder"; }
nwr_carplay_video_unit() { echo "$NWR_ROOT/etc/systemd/system/nwr-carplay-cluster.service"; }
nwr_carplay_video_dipo_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf"
}
nwr_carplay_video_nav_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/navapp.service.d/20-nwr-carplay-cluster-video.conf"
}

nwr_carplay_video_install() {
    hook_src=$NWR_PAYLOAD/carplay_cluster_hook.so
    out_src=$NWR_PAYLOAD/cluster_output.so
    dec_src=$NWR_PAYLOAD/service/nwr_carplay_cluster_decoder
    unit_src=$NWR_PAYLOAD/service/nwr-carplay-cluster.service
    if [ ! -f "$hook_src" ] || [ ! -f "$out_src" ] || [ ! -f "$dec_src" ] || [ ! -f "$unit_src" ]; then
        nwr_say "the CarPlay cluster video pieces were not all built"
        nwr_carplay_video_remove
        return 0
    fi

    nwr_copy "$hook_src" "$(nwr_carplay_video_hook_lib)"
    nwr_copy "$out_src" "$(nwr_carplay_video_output_lib)"
    nwr_copy "$dec_src" "$(nwr_carplay_video_decoder_bin)"
    chmod 755 "$(nwr_carplay_video_decoder_bin)"

    unit=$(nwr_carplay_video_unit)
    mkdir -p "$(dirname "$unit")" "$NWR_ROOT/etc/systemd/system/basic.target.wants"
    nwr_copy "$unit_src" "$unit"
    ln -sf ../nwr-carplay-cluster.service "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-carplay-cluster.service"

    dipo=$(nwr_carplay_video_dipo_dropin)
    mkdir -p "$(dirname "$dipo")"
    dipo_preload=/opt/nac_wave/lib/nwr_carplay_cluster_hook.so
    if have_feature carplay-wireless && [ -f "$NWR_PAYLOAD/nwr_carplay_wireless_dipo.so" ]; then
        dipo_preload=$dipo_preload:/opt/nac_wave/lib/nwr_carplay_wireless_dipo.so
    fi
    nwr_write_file "$dipo" 644 <<DROPEOF
# NacWave Reborn - CarPlay cluster video session hook.
#
# Loaded into the process that owns the CarPlay session. It advertises the
# cluster display (stream 111) and decrypts that stream; the stock CarPlay
# session and the main screen stay as they are. NWR_CARPLAY_CLUSTER_DEBUG=1
# makes it log what it changes and why to the journal/stderr.
#
# NOTHING HERE HAS BEEN TRIED ON A CAR. Remove this file and the library in
# /opt/nac_wave/lib to return to the stock single-screen session.
[Service]
Environment=LD_PRELOAD=$dipo_preload
Environment=NWR_CARPLAY_CLUSTER_DEBUG=1
DROPEOF

    nav=$(nwr_carplay_video_nav_dropin)
    mkdir -p "$(dirname "$nav")"
    preload=/opt/nac_wave/lib/cluster_output.so
    if have_feature cluster-nav-mirror && [ -f "$NWR_LIB_DIR/cluster_nav_mirror.so" ]; then
        preload=/opt/nac_wave/lib/cluster_nav_mirror.so:$preload
    fi
    nwr_write_file "$nav" 644 <<NAVEOF
# NacWave Reborn - CarPlay cluster video output.
#
# Loaded into the navigation process, where the cluster EGL surface is
# swapped. It receives NV12 frames from nwr-carplay-cluster.service and draws
# them over the cluster back-buffer while CarPlay is sending stream 111.
# CLUSTER_OUTPUT_DPY_IS_DEFAULT=1 treats the non-Wayland EGL_DEFAULT_DISPLAY
# (the i.MX6 framebuffer path) as the cluster; CLUSTER_OUTPUT_W/H is the
# fallback geometry match. Neither has been confirmed on a car yet.
[Service]
Environment=LD_PRELOAD=$preload
Environment=CLUSTER_OUTPUT_DPY_IS_DEFAULT=1
Environment=CLUSTER_OUTPUT_W=800
Environment=CLUSTER_OUTPUT_H=480
NAVEOF

    nwr_say "CarPlay cluster video hook: $(nwr_carplay_video_hook_lib)"
    nwr_say "CarPlay cluster video decoder: $(nwr_carplay_video_decoder_bin)"
    nwr_say "CarPlay cluster video output: $(nwr_carplay_video_output_lib)"
    nwr_say "loaded through $dipo and $nav"
    systemctl daemon-reload 2>/dev/null || true
    if systemctl restart nwr-carplay-cluster.service 2>/dev/null; then
        nwr_say "CarPlay cluster decoder started"
    else
        nwr_say "the decoder will come up at the next boot, or start it by hand:"
        nwr_say "  /opt/nac_wave/bin/nwr_carplay_cluster_decoder &"
    fi
    nwr_say "the session hook and overlay take effect when CarPlay and the navigation app next start"
}

nwr_carplay_video_remove() {
    had=0
    for f in "$(nwr_carplay_video_hook_lib)" "$(nwr_carplay_video_output_lib)" \
             "$(nwr_carplay_video_decoder_bin)" "$(nwr_carplay_video_unit)" \
             "$(nwr_carplay_video_dipo_dropin)" "$(nwr_carplay_video_nav_dropin)"; do
        [ -f "$f" ] && had=1
    done
    systemctl stop nwr-carplay-cluster.service 2>/dev/null || true
    systemctl disable nwr-carplay-cluster.service 2>/dev/null || true
    rm -f "$(nwr_carplay_video_hook_lib)" "$(nwr_carplay_video_output_lib)" \
          "$(nwr_carplay_video_decoder_bin)" "$(nwr_carplay_video_unit)" \
          "$(nwr_carplay_video_dipo_dropin)" "$(nwr_carplay_video_nav_dropin)"
    rm -f "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-carplay-cluster.service"
    if command -v nwr_carplay_wireless_dipo_fallback_refresh >/dev/null 2>&1; then
        nwr_carplay_wireless_dipo_fallback_refresh
    fi
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "CarPlay cluster video removed"
    fi
    return 0
}

# ---------------------------------------------------------------------------
# CarPlay wireless (hotspot watcher + Cinemo option hook + Bluetooth iAP2 hook)
#
# Three pieces installed together when the feature is chosen:
#   - nwr_carplay_wireless_dipo.so loaded into oip-pi-dipo.service: enables the
#     Cinemo AirPlay server and adds unifi1 to the Bonjour interface filter
#   - nwr_carplay_wireless_cpw.so loaded into the multimedia/SmartApps processes:
#     the Bluetooth ipod-player child answers the iPhone's 0x5702 request
#   - carplay-wireless-run.sh and nwr-carplay-wireless.service: keep the
#     hotspot credentials and firewall rules in step
#
# Nothing here has been tried on a car.  The hotspot must be switched on from
# the NAC menu; the phone connects to it and starts the CarPlay handover over
# its Bluetooth iAP2 link.  See features/carplay-wireless/README.md.
# ---------------------------------------------------------------------------

nwr_carplay_wireless_cpw_lib() { echo "$NWR_LIB_DIR/nwr_carplay_wireless_cpw.so"; }
nwr_carplay_wireless_dipo_lib() { echo "$NWR_LIB_DIR/nwr_carplay_wireless_dipo.so"; }
nwr_carplay_wireless_script() { echo "$NWR_LIB_DIR/carplay-wireless-run.sh"; }
nwr_carplay_wireless_unit() { echo "$NWR_ROOT/etc/systemd/system/nwr-carplay-wireless.service"; }
nwr_carplay_wireless_mms_fallback_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/mms.service.d/10-nwr-carplay-wireless-mms.conf"
}
nwr_carplay_wireless_sadp_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/ovip-core-sadp-mdw.service.d/10-nwr-carplay-wireless.conf"
}
nwr_carplay_wireless_dipo_fallback_dropin() {
    echo "$NWR_ROOT/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf"
}
nwr_carplay_wireless_config() { echo "$NWR_CONFIG_DIR/carplay-wireless.conf"; }

nwr_carplay_wireless_mms_fallback_refresh() {
    fallback=$(nwr_carplay_wireless_mms_fallback_dropin)
    if have_feature carplay-wireless && [ -f "$(nwr_carplay_wireless_cpw_lib)" ] && \
       [ ! -f "$(nwr_iap2_tap_dropin)" ]; then
        nwr_write_file "$fallback" 644 <<'EOF'
# NacWave Reborn - wireless CarPlay Bluetooth iAP2 handover.
[Service]
Environment=LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so
EOF
    else
        rm -f "$fallback"
    fi
}

nwr_carplay_wireless_dipo_fallback_refresh() {
    fallback=$(nwr_carplay_wireless_dipo_fallback_dropin)
    if have_feature carplay-wireless && [ -f "$(nwr_carplay_wireless_dipo_lib)" ] && \
       [ ! -f "$(nwr_carplay_video_dipo_dropin)" ]; then
        nwr_write_file "$fallback" 644 <<'EOF'
# NacWave Reborn - wireless CarPlay Cinemo option hook.
[Service]
Environment=LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_dipo.so
EOF
    else
        rm -f "$fallback"
    fi
}

nwr_carplay_wireless_cp_install() {
    cpw_src=$NWR_PAYLOAD/nwr_carplay_wireless_cpw.so
    dipo_src=$NWR_PAYLOAD/nwr_carplay_wireless_dipo.so
    script_src=$NWR_PAYLOAD/carplay-wireless-run.sh
    unit_src=$NWR_PAYLOAD/service/nwr-carplay-wireless.service
    if [ ! -f "$cpw_src" ] || [ ! -f "$dipo_src" ] || [ ! -f "$script_src" ] || [ ! -f "$unit_src" ]; then
        nwr_say "the wireless CarPlay pieces were not all built"
        nwr_carplay_wireless_cp_remove
        return 0
    fi
    nwr_copy "$cpw_src" "$(nwr_carplay_wireless_cpw_lib)"
    nwr_copy "$dipo_src" "$(nwr_carplay_wireless_dipo_lib)"
    nwr_copy "$script_src" "$(nwr_carplay_wireless_script)"
    chmod 755 "$(nwr_carplay_wireless_script)"

    unit=$(nwr_carplay_wireless_unit)
    mkdir -p "$(dirname "$unit")" "$NWR_ROOT/etc/systemd/system/basic.target.wants"
    nwr_copy "$unit_src" "$unit"
    ln -sf ../nwr-carplay-wireless.service "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-carplay-wireless.service"

    sadp=$(nwr_carplay_wireless_sadp_dropin)
    mkdir -p "$(dirname "$sadp")"
    nwr_write_file "$sadp" 644 <<'EOF'
# NacWave Reborn - wireless CarPlay Bluetooth iAP2 handover for the
# SmartApps middleware, which starts the Bluetooth ipod-player process.
[Service]
Environment=LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so
EOF

    conf=$(nwr_carplay_wireless_config)
    if [ ! -f "$conf" ]; then
        printf 'STEP=5\nRESTART_CARPLAY=1\nBT_OFF=0\n' | nwr_write_file "$conf" 644
    fi

    nwr_carplay_wireless_mms_fallback_refresh
    nwr_carplay_wireless_dipo_fallback_refresh

    nwr_say "wireless CarPlay option hook: $(nwr_carplay_wireless_dipo_lib)"
    nwr_say "wireless CarPlay iAP2 hook: $(nwr_carplay_wireless_cpw_lib)"
    nwr_say "wireless CarPlay watcher: $(nwr_carplay_wireless_script)"
    systemctl daemon-reload 2>/dev/null || true
    if systemctl restart nwr-carplay-wireless.service 2>/dev/null; then
        nwr_say "wireless CarPlay watcher started"
    else
        nwr_say "the wireless CarPlay watcher will start at the next boot"
    fi
    nwr_say "the hooks take effect when the CarPlay, multimedia and SmartApps services next start (a reboot)"
}

nwr_carplay_wireless_cp_remove() {
    had=0
    for f in "$(nwr_carplay_wireless_cpw_lib)" "$(nwr_carplay_wireless_dipo_lib)" \
             "$(nwr_carplay_wireless_script)" "$(nwr_carplay_wireless_unit)" \
             "$(nwr_carplay_wireless_mms_fallback_dropin)" "$(nwr_carplay_wireless_sadp_dropin)" \
             "$(nwr_carplay_wireless_dipo_fallback_dropin)"; do
        [ -f "$f" ] && had=1
    done
    systemctl stop nwr-carplay-wireless.service 2>/dev/null || true
    systemctl disable nwr-carplay-wireless.service 2>/dev/null || true
    if [ -z "$NWR_ROOT_DIR" ] && [ -f "$(nwr_carplay_wireless_script)" ]; then
        sh "$(nwr_carplay_wireless_script)" --clean 2>/dev/null || true
    fi
    rm -f "$(nwr_carplay_wireless_cpw_lib)" "$(nwr_carplay_wireless_dipo_lib)" \
          "$(nwr_carplay_wireless_script)" "$(nwr_carplay_wireless_unit)" \
          "$(nwr_carplay_wireless_mms_fallback_dropin)" "$(nwr_carplay_wireless_sadp_dropin)" \
          "$(nwr_carplay_wireless_dipo_fallback_dropin)" "$(nwr_carplay_wireless_config)"
    rm -f "$NWR_ROOT/etc/systemd/system/basic.target.wants/nwr-carplay-wireless.service"
    systemctl daemon-reload 2>/dev/null || true
    if [ "$had" = 1 ]; then
        nwr_say "wireless CarPlay removed"
    fi
    return 0
}

# ---------------------------------------------------------------------------
# Status
# ---------------------------------------------------------------------------

nwr_status() {
    echo "--- NacWave Reborn ---"
    if [ -f "$NWR_CONFIG_DIR/features" ]; then
        echo "installed features: $(tr '\n' ' ' < "$NWR_CONFIG_DIR/features")"
    else
        echo "installed features: none"
    fi
    if [ -f "$NWR_CONFIG_DIR/statusbar" ]; then
        echo "statusbar default: $(cat "$NWR_CONFIG_DIR/statusbar")"
    fi
    if [ -f "$NWR_CONFIG_DIR/startstop" ]; then
        echo "startstop default: $(cat "$NWR_CONFIG_DIR/startstop")"
    fi
    if [ -f "$NWR_CONFIG_DIR/warmup" ]; then
        echo "warmup default: $(cat "$NWR_CONFIG_DIR/warmup")"
    fi
    if [ -f "$NWR_CONFIG_DIR/versions" ]; then
        tab=$(printf '\t')
        while IFS="$tab" read -r key name value; do
            if [ -n "$name" ]; then
                echo "version: $name $value"
            fi
        done < "$NWR_CONFIG_DIR/versions"
    fi
    for f in "$(nwr_statusbar_file)" "$(nwr_internet_file)"; do
        if nwr_patched "$f"; then
            echo "patched:  $f"
        else
            echo "stock:    $f"
        fi
    done
    if [ -f "$NWR_BIN_DIR/nwr_core_service" ]; then
        echo "core service: installed"
        if nwr_service_running; then
            echo "core service: running"
        else
            echo "core service: not running"
        fi
    else
        echo "core service: not installed"
    fi
    if [ -f "$NWR_BIN_DIR/nwr_startstop_service" ]; then
        echo "startstop service: installed"
        if nwr_startstop_running; then
            echo "startstop service: running"
        else
            echo "startstop service: not running"
        fi
    else
        echo "startstop service: not installed"
    fi
    if [ -f "$NWR_BIN_DIR/nwr_warmup_service" ]; then
        echo "warmup service: installed"
        if nwr_warmup_running; then
            echo "warmup service: running"
        else
            echo "warmup service: not running"
        fi
    else
        echo "warmup service: not installed"
    fi
    if [ -f "$(nwr_cluster_nav_lib)" ]; then
        echo "cluster nav observer: installed"
        if [ -f "$(nwr_cluster_nav_dropin)" ]; then
            echo "cluster nav observer: loaded by the navigation app"
        else
            echo "cluster nav observer: not loaded"
        fi
    else
        echo "cluster nav observer: not installed"
    fi
    if [ -f "$(nwr_iap2_tap_lib)" ]; then
        echo "iAP2 session tap: installed"
        if [ -f "$(nwr_iap2_tap_dropin)" ]; then
            echo "iAP2 session tap: loaded by the multimedia service"
        else
            echo "iAP2 session tap: not loaded"
        fi
    else
        echo "iAP2 session tap: not installed"
    fi
    if [ -f "$(nwr_carplay_video_hook_lib)" ]; then
        echo "carplay cluster video hook: installed"
        if [ -f "$(nwr_carplay_video_dipo_dropin)" ]; then
            echo "carplay cluster video hook: loaded by the CarPlay service"
        else
            echo "carplay cluster video hook: not loaded"
        fi
    else
        echo "carplay cluster video hook: not installed"
    fi
    if [ -f "$(nwr_carplay_video_output_lib)" ]; then
        echo "carplay cluster video output: installed"
        if [ -f "$(nwr_carplay_video_nav_dropin)" ]; then
            echo "carplay cluster video output: loaded by the navigation app"
        else
            echo "carplay cluster video output: not loaded"
        fi
    else
        echo "carplay cluster video output: not installed"
    fi
    if [ -f "$(nwr_carplay_video_decoder_bin)" ]; then
        echo "carplay cluster video decoder: installed"
    else
        echo "carplay cluster video decoder: not installed"
    fi
    if [ -f "$(nwr_carplay_wireless_cpw_lib)" ] && [ -f "$(nwr_carplay_wireless_dipo_lib)" ]; then
        echo "wireless carplay: installed"
        if [ -f "$(nwr_carplay_wireless_sadp_dropin)" ]; then
            echo "wireless carplay: hooks configured"
        else
            echo "wireless carplay: hooks not configured"
        fi
    else
        echo "wireless carplay: not installed"
    fi
    echo "files: $NWR_BASE"
    echo "backups: $NWR_BACKUP_DIR"
}

if [ "$NWR_MODE" = status ]; then
    nwr_status
    exit 0
fi

# ---------------------------------------------------------------------------
# Uninstall
# ---------------------------------------------------------------------------

if [ "$NWR_MODE" = uninstall ]; then
    nwr_unpatch "$(nwr_statusbar_file)"
    nwr_unpatch "$(nwr_internet_file)"
    nwr_icons_remove
    nwr_startstop_remove
    nwr_warmup_remove
    nwr_cluster_nav_remove
    nwr_carplay_video_remove
    nwr_carplay_wireless_cp_remove
    rm -f "$NWR_SESSION_DIR/statusbar" "$NWR_SESSION_DIR/startstop" \
          "$NWR_SESSION_DIR/warmup"
    rm -f "$NWR_CONFIG_DIR/features" "$NWR_CONFIG_DIR/statusbar" \
          "$NWR_CONFIG_DIR/startstop" "$NWR_CONFIG_DIR/warmup" \
          "$NWR_CONFIG_DIR/versions" \
          "$NWR_BASE/version" "$NWR_LIB_DIR/carplay_music_info.so"
    nwr_service_remove
    nwr_rm_dir "$(nwr_internet_qml_dir)"
    nwr_rm_dir "$(nwr_statusbar_qml_dir)"
    nwr_say "our files removed; the stock screens are back as they were"
    nwr_ro
    nwr_status
    exit 0
fi

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------

[ -d "$NWR_PAYLOAD" ] || nwr_die "the payload is not in $NWR_PAYLOAD"

nwr_mkdirs
nwr_rw

# --- the core: the page, its entry and its state --------------------------

nwr_say "core: the page and its parts"
nwr_rm_dir "$(nwr_internet_qml_dir)"
mkdir -p "$(nwr_internet_qml_dir)"
for qml in "$NWR_PAYLOAD"/qml/Nwr*.qml; do
    nwr_copy "$qml" "$(nwr_internet_qml_dir)/$(basename "$qml")"
done
nwr_copy "$NWR_PAYLOAD/VERSION" "$NWR_BASE/version"
nwr_say "the page is in $(nwr_internet_qml_dir)"

nwr_say "core: the entry and the page in the Connected Apps screen"
nwr_insert "$(nwr_internet_file)" '^[[:space:]]*id:[[:space:]]*root[[:space:]]*$' \
    "$NWR_PAYLOAD/blocks/page-overlay.block.qml"
nwr_insert "$(nwr_internet_file)" '^[[:space:]]*//[[:space:]]*internet_6101_Button_MirrorLink[[:space:]]*$' \
    "$NWR_PAYLOAD/blocks/entry.block.qml"
nwr_icons_install

# The core service is always installed: the switches on the page need it, and
# it owns both features' state even when neither feature is chosen.
if [ -f "$NWR_PAYLOAD/service/nwr_core_service" ]; then
    nwr_copy "$NWR_PAYLOAD/service/nwr_core_service" "$NWR_BIN_DIR/nwr_core_service"
else
    nwr_say "core: the service was not in the payload"
fi

# --- the CarPlay status bar ------------------------------------------------

if have_feature carplay-status-bar; then
    nwr_say "feature: the CarPlay status bar"
    nwr_rm_dir "$(nwr_statusbar_qml_dir)"
    mkdir -p "$(nwr_statusbar_qml_dir)"
    for qml in "$NWR_PAYLOAD"/qml/CarPlay*.qml "$NWR_PAYLOAD"/qml/TemperatureControl.qml \
               "$NWR_PAYLOAD"/qml/DottedSeparator.qml; do
        [ -f "$qml" ] && nwr_copy "$qml" "$(nwr_statusbar_qml_dir)/$(basename "$qml")"
    done
    nwr_insert "$(nwr_statusbar_file)" '^[[:space:]]*id:[[:space:]]*idScreenUILogicZ5[[:space:]]*$' \
        "$NWR_PAYLOAD/blocks/statusbar.block.qml"
else
    nwr_say "feature: the CarPlay status bar was not chosen"
    nwr_unpatch "$(nwr_statusbar_file)"
    nwr_rm_dir "$(nwr_statusbar_qml_dir)"
fi

# --- Auto disable Start-Stop -------------------------------------------------

if have_feature startstop-disable; then
    nwr_say "feature: Auto disable Start-Stop"
    if [ -f "$NWR_PAYLOAD/service/nwr_startstop_service" ]; then
        nwr_copy "$NWR_PAYLOAD/service/nwr_startstop_service" "$NWR_BIN_DIR/nwr_startstop_service"
        nwr_startstop_install
    else
        nwr_say "the Start-Stop watcher was not built"
        nwr_startstop_remove
    fi
else
    nwr_say "feature: Auto disable Start-Stop was not chosen"
    nwr_startstop_remove
fi

# --- Comfort warm-up --------------------------------------------------------

if have_feature comfort-warmup; then
    nwr_say "feature: Comfort warm-up"
    if [ -f "$NWR_PAYLOAD/service/nwr_warmup_service" ]; then
        nwr_copy "$NWR_PAYLOAD/service/nwr_warmup_service" "$NWR_BIN_DIR/nwr_warmup_service"
        nwr_warmup_install
    else
        nwr_say "the Comfort warm-up watcher was not built"
        nwr_warmup_remove
    fi
else
    nwr_say "feature: Comfort warm-up was not chosen"
    nwr_warmup_remove
fi

# --- the cluster navigation observer ---------------------------------------

if have_feature cluster-nav-mirror; then
    nwr_say "feature: the cluster navigation observer"
    if [ -f "$NWR_PAYLOAD/cluster_nav_mirror.so" ]; then
        nwr_copy "$NWR_PAYLOAD/cluster_nav_mirror.so" "$(nwr_cluster_nav_lib)"
        if [ -f "$NWR_PAYLOAD/nwr_iap2_tap.so" ]; then
            nwr_copy "$NWR_PAYLOAD/nwr_iap2_tap.so" "$(nwr_iap2_tap_lib)"
        fi
        nwr_cluster_nav_install
    else
        nwr_say "the cluster navigation observer was not built"
        nwr_cluster_nav_remove
    fi
else
    nwr_say "feature: the cluster navigation observer was not chosen"
    nwr_cluster_nav_remove
fi

# --- the CarPlay cluster video feature -------------------------------------

if have_feature carplay-cluster-video; then
    nwr_say "feature: CarPlay cluster video"
    nwr_carplay_video_install
else
    nwr_say "feature: CarPlay cluster video was not chosen"
    nwr_carplay_video_remove
fi

# --- wireless CarPlay ------------------------------------------------------

if have_feature carplay-wireless; then
    nwr_say "feature: wireless CarPlay"
    nwr_carplay_wireless_cp_install
else
    nwr_say "feature: wireless CarPlay was not chosen"
    nwr_carplay_wireless_cp_remove
fi

# --- the CarPlay music feature ---------------------------------------------

if have_feature carplay-music-info; then
    nwr_say "feature: CarPlay music on the cluster"
    nwr_copy "$NWR_PAYLOAD/lib-carplay_music_info.so" "$NWR_LIB_DIR/carplay_music_info.so"
    nwr_say "the library is in $NWR_LIB_DIR; nothing loads it yet, so nothing calls it"
    nwr_say "(the component that observes a track change is not built: see that feature's design notes)"
fi

# --- what is installed, and what is on -------------------------------------

{ printf '%s\n' $NWR_FEATURES | grep . || :; } | nwr_write_file "$NWR_CONFIG_DIR/features" 644
if have_feature carplay-status-bar; then
    printf 'statusbar=1\n' | nwr_write_file "$NWR_CONFIG_DIR/statusbar" 644
else
    printf 'statusbar=0\n' | nwr_write_file "$NWR_CONFIG_DIR/statusbar" 644
fi
if have_feature startstop-disable; then
    printf 'startstop=1\n' | nwr_write_file "$NWR_CONFIG_DIR/startstop" 644
else
    printf 'startstop=0\n' | nwr_write_file "$NWR_CONFIG_DIR/startstop" 644
fi
if have_feature comfort-warmup; then
    printf 'warmup=1\n' | nwr_write_file "$NWR_CONFIG_DIR/warmup" 644
else
    printf 'warmup=0\n' | nwr_write_file "$NWR_CONFIG_DIR/warmup" 644
fi

nwr_versions_write

nwr_service_install

nwr_ro
nwr_say "done"
nwr_status
