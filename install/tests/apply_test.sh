#!/bin/sh
# ============================================================================
# install/tests/apply_test.sh — the unit-side installation, on a computer.
#
# Runs install/unit/apply.sh against a temporary unit tree: fake stock screens
# with the anchors the blocks expect, a fake payload, and a stub systemctl so
# nothing touches this machine's services. It checks that
#
#   1. installing both switch features leaves core + Start-Stop binaries, both
#      units and links, both configured defaults at 1, and both stock screens
#      patched;
#   2. running the same installation again changes nothing;
#   3. deselecting startstop-disable removes its unit/binary and sets its
#      configured default to 0 while the core stays in place;
#   4. deselecting carplay-status-bar restores its stock screen byte for byte
#      and leaves no statusbar row, while the watcher installs cleanly;
#   5. --status reports both configured defaults and the services;
#   6. --uninstall removes units, links, binaries, descriptor, Start-Stop
#      configured/session files and QML directories, restores both stock
#      screens, and keeps the backups.
#
# usage: sh install/tests/apply_test.sh
# ============================================================================

set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
APPLY="$HERE/../unit/apply.sh"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

checks=0
failed=0
check() { # condition-description passed-flag
    checks=$((checks + 1))
    if [ "$1" != 1 ]; then
        failed=$((failed + 1))
        echo "FAIL  $2"
    fi
}

expect_file() { # path
    if [ -f "$1" ]; then check 1 "$2"; else check 0 "$2"; fi
}
expect_absent() { # path
    if [ ! -e "$1" ] && [ ! -L "$1" ]; then check 1 "$2"; else check 0 "$2"; fi
}
expect_line() { # file exact-line
    if grep -qxF -- "$2" "$1" 2>/dev/null; then check 1 "$3"; else check 0 "$3"; fi
}
expect_no_line() { # file exact-line
    if grep -qxF -- "$2" "$1" 2>/dev/null; then check 0 "$3"; else check 1 "$3"; fi
}
expect_contains() { # file pattern
    if grep -q -- "$2" "$1" 2>/dev/null; then check 1 "$3"; else check 0 "$3"; fi
}
expect_no_contains() { # file pattern
    if grep -q -- "$2" "$1" 2>/dev/null; then check 0 "$3"; else check 1 "$3"; fi
}

mkdir -p "$tmp/bin" "$tmp/data" "$tmp/root/etc" "$tmp/root/usr" \
         "$tmp/session" "$tmp/payload/qml" "$tmp/payload/blocks" \
         "$tmp/payload/assets" "$tmp/payload/service" "$tmp/original"

# --- the stub systemctl ----------------------------------------------------

cat > "$tmp/bin/systemctl" <<'SH'
#!/bin/sh
printf '%s\n' "$*" >> "$NWR_TEST_SYSTEMCTL_LOG"
unit=""
for arg in "$@"; do
    case "$arg" in
        nwr-*.service) unit=$arg ;;
    esac
done
marker="$NWR_TEST_SYSTEMCTL_LOG.running.$unit"
case "${1:-}" in
    is-active) [ -n "$unit" ] && [ -f "$marker" ]; exit $? ;;
    restart|start) [ -n "$unit" ] && : > "$marker"; exit 0 ;;
    stop) [ -n "$unit" ] && rm -f "$marker"; exit 0 ;;
    *) exit 0 ;;
esac
SH
chmod 755 "$tmp/bin/systemctl"
PATH="$tmp/bin:$PATH"
export PATH
NWR_TEST_SYSTEMCTL_LOG="$tmp/systemctl.log"
export NWR_TEST_SYSTEMCTL_LOG

# --- the fake unit trees ---------------------------------------------------

statusbar_stock="$tmp/data/HMIApplications/UIFramework/UIFwkApplications/HMIInternalApplication/qml/StatusBar/ScreenUILogicZ4.qml"
internet_stock="$tmp/data/HMIApplications/Conn/Internet/qml/InternetHMILib/INTERNET_0006SkinLogic.qml"
mkdir -p "$(dirname "$statusbar_stock")" "$(dirname "$internet_stock")"
cat > "$statusbar_stock" <<'QML'
Item {
    id: idScreenUILogicZ5

    Item { id: stock }
}
QML
cat > "$internet_stock" <<'QML'
Item {
    id: root

    // internet_6101_Button_MirrorLink
    Button { id: mirrorlink }
}
QML
cp "$statusbar_stock" "$tmp/original/statusbar.qml"
cp "$internet_stock" "$tmp/original/internet.qml"

# The unit's own navapp.service drop-in, which our installation must never
# touch: the observer adds its own file beside it.
mkdir -p "$tmp/root/etc/systemd/system/navapp.service.d"
printf '%s\n' '[Service]' 'User=stdOVIPuser' \
    > "$tmp/root/etc/systemd/system/navapp.service.d/restrict.conf"

# The same for the multimedia service, which starts the process that owns the
# accessory session: the tap adds a drop-in beside the stock ones.
mkdir -p "$tmp/root/etc/systemd/system/mms.service.d"
printf '%s\n' '[Service]' 'User=media' \
    > "$tmp/root/etc/systemd/system/mms.service.d/restrict.conf"
printf '%s\n' '[Service]' 'SupplementaryGroups=stdOVIP' \
    > "$tmp/root/etc/systemd/system/mms.service.d/ovip-plugin-std.conf"

# --- the fake payload ------------------------------------------------------

payload=$tmp/payload
printf '9.9.9-test\n' > "$payload/VERSION"
mkdir -p "$payload/versions"
printf '9.9.9-test\n' > "$payload/versions/nacwavereborn-core"
printf '1.2.3\n' > "$payload/versions/carplay-status-bar"
printf '4.5.6\n' > "$payload/versions/carplay-music-info"
printf '7.8.9\n' > "$payload/versions/startstop-disable"
printf '3.3.3\n' > "$payload/versions/comfort-warmup"
printf '2.2.2\n' > "$payload/versions/cluster-nav-mirror"
printf '0.2.0-test\n' > "$payload/versions/carplay-cluster-video"
printf '0.1.0-beta\n' > "$payload/versions/carplay-wireless"
printf '// NwrState fixture\n' > "$payload/qml/NwrState.qml"
printf '// CarPlayStatusBar fixture\n' > "$payload/qml/CarPlayStatusBar.qml"
printf '// TemperatureControl fixture\n' > "$payload/qml/TemperatureControl.qml"
printf '// DottedSeparator fixture\n' > "$payload/qml/DottedSeparator.qml"
for image in nwr nwr_click nwr_disable; do
    printf 'png fixture\n' > "$payload/assets/$image.png"
done
printf '%s\n' '// >>> NWR test page-overlay' '// page overlay block' \
    '// <<< NWR test page-overlay' > "$payload/blocks/page-overlay.block.qml"
printf '%s\n' '// >>> NWR test entry' '// entry block' \
    '// <<< NWR test entry' > "$payload/blocks/entry.block.qml"
printf '%s\n' '// >>> NWR test statusbar' '// statusbar block' \
    '// <<< NWR test statusbar' > "$payload/blocks/statusbar.block.qml"
printf 'core binary fixture\n' > "$payload/service/nwr_core_service"
printf 'startstop binary fixture\n' > "$payload/service/nwr_startstop_service"
printf 'warmup binary fixture\n' > "$payload/service/nwr_warmup_service"
printf 'cluster nav observer fixture\n' > "$payload/cluster_nav_mirror.so"
printf 'iap2 session tap fixture\n' > "$payload/nwr_iap2_tap.so"
printf 'carplay video hook fixture\n' > "$payload/carplay_cluster_hook.so"
printf 'cluster output fixture\n' > "$payload/cluster_output.so"
printf 'carplay video decoder fixture\n' > "$payload/service/nwr_carplay_cluster_decoder"
printf 'wireless CarPlay iAP2 hook fixture\n' > "$payload/nwr_carplay_wireless_cpw.so"
printf 'wireless CarPlay Cinemo hook fixture\n' > "$payload/nwr_carplay_wireless_dipo.so"
printf '#!/bin/sh\nexit 0\n' > "$payload/carplay-wireless-run.sh"
printf '%s\n' '[Unit]' 'Description=NacWave Reborn test wireless CarPlay watcher' \
    > "$payload/service/nwr-carplay-wireless.service"
printf '<SFW/>\n' > "$payload/service/NacWaveRebornService.xml"
printf '%s\n' '[Unit]' 'Description=NacWave Reborn test watcher' \
    > "$payload/service/nwr-startstop.service"
printf '%s\n' '[Unit]' 'Description=NacWave Reborn test warmup watcher' \
    > "$payload/service/nwr-warmup.service"
printf '%s\n' '[Unit]' 'Description=NacWave Reborn test carplay cluster decoder' \
    > "$payload/service/nwr-carplay-cluster.service"

# --- the test environment --------------------------------------------------

NWR_BASE_DIR=$tmp/opt/nac_wave
NWR_DATA_DIR=$tmp/data
NWR_ROOT_DIR=$tmp/root
NWR_PAYLOAD_DIR=$payload
NWR_SESSION_DIR=$tmp/session
export NWR_BASE_DIR NWR_DATA_DIR NWR_ROOT_DIR NWR_PAYLOAD_DIR NWR_SESSION_DIR
base=$NWR_BASE_DIR
root=$NWR_ROOT_DIR
units=$root/etc/systemd/system
wants=$units/basic.target.wants

run_apply() {
    sh "$APPLY" "$@"
}

# --- 1. install the switch features ---------------------------------------

run_apply --features "carplay-status-bar startstop-disable comfort-warmup cluster-nav-mirror carplay-cluster-video"

expect_file "$base/version" "the version is installed"
check "$( [ "$(cat "$base/version")" = '9.9.9-test' ] && echo 1 || echo 0 )" \
    "the installed version is the payload's"
expect_file "$base/config/features" "the installed features list is written"
expect_line "$base/config/features" "carplay-status-bar" \
    "the status bar is in the installed features list"
expect_contains "$base/config/features" "^startstop-disable$" \
    "Auto disable Start-Stop is in the installed features list"
expect_contains "$base/config/features" "^comfort-warmup$" \
    "Comfort warm-up is in the installed features list"
expect_contains "$base/config/features" "^cluster-nav-mirror$" \
    "the cluster navigation observer is in the installed features list"
check "$( [ "$(cat "$base/config/statusbar")" = 'statusbar=1' ] && echo 1 || echo 0 )" \
    "the status bar configured default is 1"
check "$( [ "$(cat "$base/config/startstop")" = 'startstop=1' ] && echo 1 || echo 0 )" \
    "the Start-Stop configured default is 1"
check "$( [ "$(cat "$base/config/warmup")" = 'warmup=1' ] && echo 1 || echo 0 )" \
    "the Comfort warm-up configured default is 1"
expect_file "$base/config/versions" "the versions file is written"
if find "$tmp/opt" "$tmp/root" "$tmp/data" \( -name '*.nwr-new' -o -name '*.nwr-old' -o -name '*.part' \) 2>/dev/null | grep -q .; then
    check 0 "no temporary or partial files remain after installation"
else
    check 1 "no temporary or partial files remain after installation"
fi
expect_line "$base/config/versions" "$(printf 'nwr-core\tNWR Core\t9.9.9-test')" \
    "the versions file lists the core"
expect_line "$base/config/versions" "$(printf 'carplay-status-bar\tCarPlay status bar\t1.2.3')" \
    "the versions file lists the status bar with its version"
expect_line "$base/config/versions" "$(printf 'startstop-disable\tAuto disable Start-Stop\t7.8.9')" \
    "the versions file lists the Start-Stop watcher with its version"
expect_line "$base/config/versions" "$(printf 'comfort-warmup\tComfort warm-up\t3.3.3')" \
    "the versions file lists the Comfort warm-up watcher with its version"
expect_line "$base/config/versions" "$(printf 'cluster-nav-mirror\tCluster nav mirror\t2.2.2')" \
    "the versions file lists the cluster navigation observer with its version"
expect_no_contains "$base/config/versions" "carplay-music-info" \
    "a feature that is not installed is not in the versions file"
check "$( [ -x "$base/bin/nwr_core_service" ] && echo 1 || echo 0 )" \
    "the core service binary is installed executable"
check "$( [ -x "$base/bin/nwr_startstop_service" ] && echo 1 || echo 0 )" \
    "the Start-Stop watcher binary is installed executable"
expect_file "$base/bin/nwr_core_service" "the core service binary exists"
expect_file "$base/bin/nwr_startstop_service" "the watcher binary exists"
check "$( [ -x "$base/bin/nwr_warmup_service" ] && echo 1 || echo 0 )" \
    "the Comfort warm-up binary is installed executable"
expect_file "$base/bin/nwr_warmup_service" "the warmup binary exists"
expect_file "$units/nwr-warmup.service" "the warmup unit is written"
if [ -L "$wants/nwr-warmup.service" ]; then check 1 "the warmup unit is linked"; else check 0 "the warmup unit is linked"; fi
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "restart nwr-warmup.service" \
    "the warmup watcher is started or restarted"
expect_file "$base/lib/cluster_nav_mirror.so" \
    "the cluster navigation observer library is installed"
expect_file "$root/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf" \
    "the preload drop-in is written"
expect_contains "$root/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/cluster_nav_mirror.so" \
    "the drop-in preloads the observer library"
expect_contains "$root/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf" \
    "CLUSTER_NAV_MIRROR_APPLY=1" \
    "the observer's drop-in switches the apply path on"
expect_file "$root/etc/systemd/system/navapp.service.d/restrict.conf" \
    "the unit's own navapp drop-in is left alone"
expect_file "$base/lib/nwr_iap2_tap.so" \
    "the iAP2 session tap library is installed"
expect_file "$root/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf" \
    "the session tap's preload drop-in is written"
expect_contains "$root/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_iap2_tap.so" \
    "the session tap's drop-in preloads its library"
expect_contains "$root/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf" \
    "CLUSTER_NAV_MIRROR_UPSTREAM=1" \
    "the session tap's drop-in switches the upstream path on"
expect_file "$root/etc/systemd/system/mms.service.d/restrict.conf" \
    "the multimedia service's own drop-in is left alone"
expect_file "$root/etc/systemd/system/mms.service.d/ovip-plugin-std.conf" \
    "and so is its plugin drop-in"
expect_line "$base/config/versions" "$(printf 'carplay-cluster-video\tCarPlay cluster video\t0.2.0-test')" \
    "the versions file lists CarPlay cluster video with its version"
expect_file "$base/lib/nwr_carplay_cluster_hook.so" \
    "the CarPlay cluster video session hook is installed"
expect_file "$base/lib/cluster_output.so" \
    "the CarPlay cluster video output library is installed"
check "$( [ -x "$base/bin/nwr_carplay_cluster_decoder" ] && echo 1 || echo 0 )" \
    "the CarPlay cluster video decoder is installed executable"
expect_file "$units/nwr-carplay-cluster.service" "the CarPlay cluster decoder unit is written"
if [ -L "$wants/nwr-carplay-cluster.service" ]; then check 1 "the CarPlay cluster decoder unit is linked"; else check 0 "the CarPlay cluster decoder unit is linked"; fi
expect_file "$root/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf" \
    "the CarPlay service drop-in is written"
expect_contains "$root/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_cluster_hook.so" \
    "the CarPlay service drop-in preloads the session hook"
expect_file "$root/etc/systemd/system/navapp.service.d/20-nwr-carplay-cluster-video.conf" \
    "the cluster output drop-in is written"
expect_contains "$root/etc/systemd/system/navapp.service.d/20-nwr-carplay-cluster-video.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/cluster_nav_mirror.so:/opt/nac_wave/lib/cluster_output.so" \
    "the cluster output drop-in keeps the navigation observer preloaded too"
check "$( [ -f "$root/etc/systemd/system/navapp.service.d/restrict.conf" ] && echo 1 || echo 0 )" \
    "the unit's own navapp drop-in survives the cluster output drop-in"
expect_file "$units/nwr-core.service" "the core service unit is written"
expect_file "$units/nwr-startstop.service" "the watcher unit is written"
if [ -L "$wants/nwr-core.service" ]; then check 1 "the core unit is linked"; else check 0 "the core unit is linked"; fi
if [ -L "$wants/nwr-startstop.service" ]; then check 1 "the watcher unit is linked"; else check 0 "the watcher unit is linked"; fi
check "$( [ "$(readlink "$wants/nwr-startstop.service")" = '../nwr-startstop.service' ] && echo 1 || echo 0 )" \
    "the watcher link points at its unit"
expect_file "$root/usr/share/ovip/AppFwk/NacWaveRebornService.xml" \
    "the core service descriptor is installed"
expect_file "$(dirname "$statusbar_stock")/nwr/CarPlayStatusBar.qml" \
    "the status bar QML is placed beside the stock screen"
expect_file "$(dirname "$internet_stock")/nwr/NwrState.qml" \
    "the core page QML is placed beside the Internet screen"
expect_contains "$statusbar_stock" ">>> NWR test statusbar" \
    "the status bar screen is patched"
expect_contains "$internet_stock" ">>> NWR test page-overlay" \
    "the Connected Apps page overlay is patched"
expect_contains "$internet_stock" ">>> NWR test entry" \
    "the Connected Apps entry is patched"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "restart nwr-core.service" \
    "the core service is started or restarted"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "restart nwr-startstop.service" \
    "the watcher is started or restarted"

status=$(run_apply --status)
check "$(printf '%s\n' "$status" | grep -qx 'startstop default: startstop=1' && echo 1 || echo 0)" \
    "--status reports the Start-Stop configured default"
check "$(printf '%s\n' "$status" | grep -qx 'statusbar default: statusbar=1' && echo 1 || echo 0)" \
    "--status reports the status bar configured default"
check "$(printf '%s\n' "$status" | grep -qx 'startstop service: installed' && echo 1 || echo 0)" \
    "--status reports the watcher installed"
check "$(printf '%s\n' "$status" | grep -qx 'startstop service: running' && echo 1 || echo 0)" \
    "--status reports the watcher running"
check "$(printf '%s\n' "$status" | grep -qx 'core service: running' && echo 1 || echo 0)" \
    "--status reports the core service running"
check "$(printf '%s\n' "$status" | grep -qxF 'version: NWR Core 9.9.9-test' && echo 1 || echo 0)" \
    "--status reports the core version"
check "$(printf '%s\n' "$status" | grep -qxF 'version: CarPlay status bar 1.2.3' && echo 1 || echo 0)" \
    "--status reports the status bar version"
check "$(printf '%s\n' "$status" | grep -qxF 'version: Auto disable Start-Stop 7.8.9' && echo 1 || echo 0)" \
    "--status reports the Start-Stop version"
check "$(printf '%s\n' "$status" | grep -qx 'warmup default: warmup=1' && echo 1 || echo 0)" \
    "--status reports the Comfort warm-up default"
check "$(printf '%s\n' "$status" | grep -qx 'warmup service: installed' && echo 1 || echo 0)" \
    "--status reports the warmup watcher installed"
check "$(printf '%s\n' "$status" | grep -qxF 'version: Comfort warm-up 3.3.3' && echo 1 || echo 0)" \
    "--status reports the Comfort warm-up version"
check "$(printf '%s\n' "$status" | grep -qx 'cluster nav observer: installed' && echo 1 || echo 0)" \
    "--status reports the cluster nav observer installed"
check "$(printf '%s\n' "$status" | grep -qx 'cluster nav observer: loaded by the navigation app' && echo 1 || echo 0)" \
    "--status reports the cluster nav observer loaded"
check "$(printf '%s\n' "$status" | grep -qx 'iAP2 session tap: installed' && echo 1 || echo 0)" \
    "--status reports the iAP2 session tap installed"
check "$(printf '%s\n' "$status" | grep -qx 'iAP2 session tap: loaded by the multimedia service' && echo 1 || echo 0)" \
    "--status reports the iAP2 session tap loaded"
check "$(printf '%s\n' "$status" | grep -qxF 'version: Cluster nav mirror 2.2.2' && echo 1 || echo 0)" \
    "--status reports the cluster nav observer version"

# --- 2. idempotence --------------------------------------------------------

before_statusbar=$(cat "$statusbar_stock")
before_internet=$(cat "$internet_stock")
run_apply --features "carplay-status-bar startstop-disable comfort-warmup cluster-nav-mirror"
check "$( [ "$(cat "$statusbar_stock")" = "$before_statusbar" ] && echo 1 || echo 0 )" \
    "a second install leaves the status bar screen byte for byte"
check "$( [ "$(cat "$internet_stock")" = "$before_internet" ] && echo 1 || echo 0 )" \
    "a second install leaves the Internet screen byte for byte"
check "$( [ "$(grep -c '>>> NWR test statusbar' "$statusbar_stock")" = 1 ] && echo 1 || echo 0 )" \
    "the status bar block is inserted once"
check "$( [ "$(grep -c '>>> NWR test entry' "$internet_stock")" = 1 ] && echo 1 || echo 0 )" \
    "the entry block is inserted once"

# --- 3. deselect startstop-disable -----------------------------------------

run_apply --features "carplay-status-bar comfort-warmup cluster-nav-mirror"
expect_no_line "$base/config/features" "startstop-disable" \
    "deselecting Start-Stop removes it from the installed list"
check "$( [ "$(cat "$base/config/startstop")" = 'startstop=0' ] && echo 1 || echo 0 )" \
    "deselecting Start-Stop sets its configured default to 0"
check "$( [ "$(cat "$base/config/statusbar")" = 'statusbar=1' ] && echo 1 || echo 0 )" \
    "the status bar stays configured on"
expect_absent "$base/bin/nwr_startstop_service" \
    "deselecting Start-Stop removes its binary"
expect_absent "$units/nwr-startstop.service" \
    "deselecting Start-Stop removes its unit"
expect_absent "$wants/nwr-startstop.service" \
    "deselecting Start-Stop removes its boot link"
expect_no_contains "$base/config/versions" "startstop-disable" \
    "deselecting Start-Stop drops it from the versions file"
expect_file "$base/bin/nwr_core_service" "the core binary remains installed"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "stop nwr-startstop.service" \
    "deselecting Start-Stop stops the watcher"
expect_file "$base/bin/nwr_warmup_service" \
    "the Comfort warm-up watcher stays when only Start-Stop is deselected"
check "$( [ "$(cat "$base/config/warmup")" = 'warmup=1' ] && echo 1 || echo 0 )" \
    "the Comfort warm-up default stays 1"

# --- 3b. deselect comfort-warmup -------------------------------------------

run_apply --features "carplay-status-bar cluster-nav-mirror"
expect_no_line "$base/config/features" "comfort-warmup" \
    "deselecting Comfort warm-up removes it from the installed list"
check "$( [ "$(cat "$base/config/warmup")" = 'warmup=0' ] && echo 1 || echo 0 )" \
    "deselecting Comfort warm-up sets its configured default to 0"
expect_absent "$base/bin/nwr_warmup_service" \
    "deselecting Comfort warm-up removes its binary"
expect_absent "$units/nwr-warmup.service" \
    "deselecting Comfort warm-up removes its unit"
expect_absent "$wants/nwr-warmup.service" \
    "deselecting Comfort warm-up removes its boot link"
expect_no_contains "$base/config/versions" "comfort-warmup" \
    "deselecting Comfort warm-up drops it from the versions file"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "stop nwr-warmup.service" \
    "deselecting Comfort warm-up stops the watcher"

# --- 3c. deselect cluster-nav-mirror ---------------------------------------

run_apply --features "carplay-status-bar"
expect_no_line "$base/config/features" "cluster-nav-mirror" \
    "deselecting the cluster nav observer removes it from the installed list"
expect_absent "$base/lib/cluster_nav_mirror.so" \
    "deselecting the cluster nav observer removes its library"
expect_absent "$root/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf" \
    "deselecting the cluster nav observer removes the preload drop-in"
expect_file "$root/etc/systemd/system/navapp.service.d/restrict.conf" \
    "the unit's own navapp drop-in survives the removal"
expect_absent "$base/lib/nwr_iap2_tap.so" \
    "deselecting the cluster nav observer removes the session tap too"
expect_absent "$root/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf" \
    "and its preload drop-in"
expect_file "$root/etc/systemd/system/mms.service.d/ovip-plugin-std.conf" \
    "the multimedia service's own drop-ins survive"
expect_no_contains "$base/config/versions" "cluster-nav-mirror" \
    "deselecting the cluster nav observer drops it from the versions file"

# --- 4. deselect the status bar, keep Start-Stop ---------------------------

session_marker=$tmp/session/startstop
printf 'startstop=1\n' > "$session_marker"
printf 'statusbar=1\n' > "$tmp/session/statusbar"
run_apply --features "startstop-disable"
check "$( [ "$(cat "$statusbar_stock")" = "$(cat "$tmp/original/statusbar.qml")" ] && echo 1 || echo 0 )" \
    "deselecting the status bar restores its stock screen byte for byte"
check "$( [ "$(cat "$base/config/statusbar")" = 'statusbar=0' ] && echo 1 || echo 0 )" \
    "deselecting the status bar sets its configured default to 0"
check "$( [ "$(cat "$base/config/startstop")" = 'startstop=1' ] && echo 1 || echo 0 )" \
    "the Start-Stop configured default is 1 again"
expect_absent "$(dirname "$statusbar_stock")/nwr" \
    "deselecting the status bar removes its QML directory"
expect_contains "$base/config/features" "^startstop-disable$" \
    "Start-Stop is in the installed list"
expect_no_line "$base/config/features" "carplay-status-bar" \
    "the status bar is not in the installed list"
check "$( [ -x "$base/bin/nwr_startstop_service" ] && echo 1 || echo 0 )" \
    "the Start-Stop watcher binary is installed"
expect_file "$units/nwr-startstop.service" "the Start-Stop watcher unit is installed"
expect_file "$base/bin/nwr_core_service" "the core binary stays without the status bar"
expect_no_contains "$base/config/versions" "carplay-status-bar" \
    "the versions file follows the installed features"
expect_line "$base/config/versions" "$(printf 'nwr-core\tNWR Core\t9.9.9-test')" \
    "the core stays in the versions file"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "restart nwr-core.service" \
    "the core service is started even without the status bar feature"

# --- 5. uninstall ----------------------------------------------------------

run_apply --uninstall

check "$( [ "$(cat "$statusbar_stock")" = "$(cat "$tmp/original/statusbar.qml")" ] && echo 1 || echo 0 )" \
    "uninstall restores the status bar screen byte for byte"
check "$( [ "$(cat "$internet_stock")" = "$(cat "$tmp/original/internet.qml")" ] && echo 1 || echo 0 )" \
    "uninstall restores the Internet screen byte for byte"
expect_absent "$base/bin/nwr_core_service" "uninstall removes the core binary"
expect_absent "$base/bin/nwr_startstop_service" "uninstall removes the watcher binary"
expect_absent "$base/bin/nwr_warmup_service" "uninstall removes the warmup binary"
expect_absent "$base/lib/cluster_nav_mirror.so" "uninstall removes the cluster nav library"
expect_absent "$root/etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf" \
    "uninstall removes the cluster nav preload drop-in"
expect_file "$root/etc/systemd/system/navapp.service.d/restrict.conf" \
    "uninstall leaves the unit's own navapp drop-in"
expect_absent "$base/lib/nwr_iap2_tap.so" "uninstall removes the iAP2 session tap"
expect_absent "$root/etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf" \
    "uninstall removes the session tap's preload drop-in"
expect_file "$root/etc/systemd/system/mms.service.d/restrict.conf" \
    "uninstall leaves the multimedia service's own drop-in"
expect_absent "$units/nwr-core.service" "uninstall removes the core unit"
expect_absent "$units/nwr-startstop.service" "uninstall removes the watcher unit"
expect_absent "$units/nwr-warmup.service" "uninstall removes the warmup unit"
expect_absent "$wants/nwr-core.service" "uninstall removes the core boot link"
expect_absent "$wants/nwr-startstop.service" "uninstall removes the watcher boot link"
expect_absent "$wants/nwr-warmup.service" "uninstall removes the warmup boot link"
expect_absent "$root/usr/share/ovip/AppFwk/NacWaveRebornService.xml" \
    "uninstall removes the core descriptor"
expect_absent "$base/config/startstop" "uninstall removes the Start-Stop configured default"
expect_absent "$base/config/warmup" "uninstall removes the Comfort warm-up configured default"
expect_absent "$base/config/statusbar" "uninstall removes the status bar configured default"
expect_absent "$base/config/features" "uninstall removes the installed features list"
expect_absent "$base/config/versions" "uninstall removes the versions file"
expect_absent "$session_marker" "uninstall removes the Start-Stop session state"
expect_absent "$tmp/session/statusbar" "uninstall removes the status bar session state"
expect_absent "$base/version" "uninstall removes the installed version"
expect_absent "$(dirname "$statusbar_stock")/nwr" \
    "uninstall removes the status bar QML directory"
expect_absent "$(dirname "$internet_stock")/nwr" \
    "uninstall removes the core QML directory"
check "$( [ -d "$base/backup" ] && echo 1 || echo 0 )" \
    "uninstall keeps the backups"
status=$(run_apply --status)
check "$(printf '%s\n' "$status" | grep -qx 'startstop service: not installed' && echo 1 || echo 0)" \
    "--status after uninstall reports no watcher"
check "$(printf '%s\n' "$status" | grep -qx 'warmup service: not installed' && echo 1 || echo 0)" \
    "--status after uninstall reports no warmup watcher"
check "$(printf '%s\n' "$status" | grep -q '^version:' && echo 0 || echo 1)" \
    "--status after uninstall reports no versions"
check "$(printf '%s\n' "$status" | grep -qx 'core service: installed' && echo 0 || echo 1)" \
    "--status after uninstall no longer reports the core binary installed"
check "$(printf '%s\n' "$status" | grep -qx 'installed features: none' && echo 1 || echo 0)" \
    "--status after uninstall reports no installed features"

# --- 6. wireless CarPlay alone: fallback preload drop-ins -----------------

run_apply --features "carplay-wireless"
expect_file "$base/lib/nwr_carplay_wireless_cpw.so" "the wireless CarPlay iAP2 hook is installed"
expect_file "$base/lib/nwr_carplay_wireless_dipo.so" "the wireless CarPlay Cinemo hook is installed"
check "$( [ -x "$base/lib/carplay-wireless-run.sh" ] && echo 1 || echo 0 )" \
    "the wireless CarPlay watcher script is installed executable"
expect_file "$units/nwr-carplay-wireless.service" "the wireless CarPlay unit is written"
if [ -L "$wants/nwr-carplay-wireless.service" ]; then check 1 "the wireless CarPlay unit is linked"; else check 0 "the wireless CarPlay unit is linked"; fi
expect_line "$base/config/features" "carplay-wireless" "wireless CarPlay is in the installed features list"
expect_line "$base/config/versions" "$(printf 'carplay-wireless\tCarPlay wireless\t0.1.0-beta')" \
    "the versions file lists wireless CarPlay"
expect_file "$root/etc/systemd/system/mms.service.d/10-nwr-carplay-wireless-mms.conf" \
    "the mms fallback preload drop-in is written"
expect_contains "$root/etc/systemd/system/mms.service.d/10-nwr-carplay-wireless-mms.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so" \
    "the mms fallback loads the wireless iAP2 hook"
expect_file "$root/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf" \
    "the dipo fallback preload drop-in is written"
expect_contains "$root/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_dipo.so" \
    "the dipo fallback loads the Cinemo option hook"
expect_file "$root/etc/systemd/system/ovip-core-sadp-mdw.service.d/10-nwr-carplay-wireless.conf" \
    "the SmartApps preload drop-in is written"
expect_contains "$root/etc/systemd/system/ovip-core-sadp-mdw.service.d/10-nwr-carplay-wireless.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so" \
    "the SmartApps drop-in loads the wireless iAP2 hook"
expect_contains "$NWR_TEST_SYSTEMCTL_LOG" "restart nwr-carplay-wireless.service" \
    "the wireless CarPlay watcher is started"
check "$( [ -f "$base/config/carplay-wireless.conf" ] && echo 1 || echo 0 )" \
    "the wireless CarPlay default settings file is written"
status=$(run_apply --status)
check "$(printf '%s\n' "$status" | grep -qx 'wireless carplay: installed' && echo 1 || echo 0)" \
    "--status reports wireless CarPlay installed"
check "$(printf '%s\n' "$status" | grep -qx 'wireless carplay: hooks configured' && echo 1 || echo 0)" \
    "--status reports wireless CarPlay hooks configured"

# --- 7. wireless CarPlay combined with both preload users ----------------

run_apply --features "cluster-nav-mirror carplay-cluster-video carplay-wireless"
expect_contains "$units/mms.service.d/10-nwr-iap2-tap.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_iap2_tap.so:/opt/nac_wave/lib/nwr_carplay_wireless_cpw.so" \
    "the session tap drop-in includes the wireless iAP2 hook"
expect_absent "$units/mms.service.d/10-nwr-carplay-wireless-mms.conf" \
    "the mms fallback drop-in is removed when the session tap owns that drop-in"
expect_contains "$units/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf" \
    "LD_PRELOAD=/opt/nac_wave/lib/nwr_carplay_cluster_hook.so:/opt/nac_wave/lib/nwr_carplay_wireless_dipo.so" \
    "the CarPlay cluster drop-in includes the wireless Cinemo hook"
expect_absent "$units/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf" \
    "the dipo fallback drop-in is removed when the cluster video feature owns that drop-in"

# --- 8. back to wireless alone, then uninstall ----------------------------

run_apply --features "carplay-wireless"
expect_absent "$units/mms.service.d/10-nwr-iap2-tap.conf" \
    "removing the session tap removes its drop-in"
expect_file "$units/mms.service.d/10-nwr-carplay-wireless-mms.conf" \
    "the mms fallback drop-in returns when only wireless CarPlay remains"
expect_absent "$units/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf" \
    "removing the cluster video feature removes its drop-in"
expect_file "$units/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf" \
    "the dipo fallback drop-in returns when only wireless CarPlay remains"
run_apply --uninstall
expect_absent "$base/lib/nwr_carplay_wireless_cpw.so" "uninstall removes the wireless iAP2 hook"
expect_absent "$base/lib/nwr_carplay_wireless_dipo.so" "uninstall removes the wireless Cinemo hook"
expect_absent "$base/lib/carplay-wireless-run.sh" "uninstall removes the wireless watcher script"
expect_absent "$units/nwr-carplay-wireless.service" "uninstall removes the wireless watcher unit"
expect_absent "$wants/nwr-carplay-wireless.service" "uninstall removes the wireless watcher boot link"
expect_absent "$root/etc/systemd/system/ovip-core-sadp-mdw.service.d/10-nwr-carplay-wireless.conf" \
    "uninstall removes the SmartApps preload drop-in"
expect_absent "$root/etc/systemd/system/mms.service.d/10-nwr-carplay-wireless-mms.conf" \
    "uninstall removes the mms fallback drop-in"
expect_absent "$root/etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-wireless-dipo.conf" \
    "uninstall removes the dipo fallback drop-in"
expect_absent "$base/config/carplay-wireless.conf" "uninstall removes the wireless CarPlay settings file"
status=$(run_apply --status)
check "$(printf '%s\n' "$status" | grep -qx 'wireless carplay: not installed' && echo 1 || echo 0)" \
    "--status after uninstall reports no wireless CarPlay"

echo "$checks checks, $failed failed"
[ "$failed" = 0 ] || exit 1
