#!/bin/sh
# Host test for the wireless CarPlay watcher: stubbed Wi-Fi service, hostapd,
# iptables and systemd in a private temporary tree.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT="$HERE/../install/carplay-wireless-run.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

checks=0
failed=0
check() { checks=$((checks + 1)); [ "$1" = 1 ] || { failed=$((failed + 1)); echo "FAIL  $2"; }; }

mkdir -p "$tmp/bin" "$tmp/tmp" "$tmp/root/proc/net"
: > "$tmp/iptables.rules"
: > "$tmp/systemctl.log"
echo up > "$tmp/ap"

cat > "$tmp/bin/iwconfig" <<'SH'
#!/bin/sh
[ "$(cat "$NWR_TEST_AP_FILE")" = up ] || { echo "unifi1 IEEE 802.11 ESSID:\"NAC\""; exit 0; }
echo "unifi1 IEEE 802.11 ESSID:\"NAC\" Mode:Master Frequency:2.437 GHz Access Point: 00:11:22:33:44:55"
SH
cat > "$tmp/bin/ifconfig" <<'SH'
#!/bin/sh
[ "$(cat "$NWR_TEST_AP_FILE")" = up ] || { echo "unifi1 Link encap:Ethernet"; exit 0; }
echo "unifi1 Link encap:Ethernet"
echo "          inet addr:192.168.1.1  Bcast:192.168.1.255  Mask:255.255.255.0"
SH
cat > "$tmp/bin/dbus-send" <<'SH'
#!/bin/sh
[ "$(cat "$NWR_TEST_AP_FILE")" = up ] || exit 1
cat <<'OUT'
method return time=1 sender=:1.1 -> destination=:1.2 serial=1 reply_serial=2
   struct {
      uint32 6
      uint32 2
      string "secret-pass"
      uint32 0
      uint32 0
      string "Test NAC"
   }
OUT
SH
cat > "$tmp/bin/iptables" <<'SH'
#!/bin/sh
[ "$1" = "-w" ] && shift
op=$1
[ -n "$op" ] || exit 1
shift
case "$op" in
  -C) grep -qxF -- "$*" "$NWR_TEST_RULES" && exit 0 || exit 1 ;;
  -A) echo "$*" >> "$NWR_TEST_RULES"; echo "A $*" >> "$NWR_TEST_IPT_LOG"; exit 0 ;;
  -D) grep -vxF -- "$*" "$NWR_TEST_RULES" > "$NWR_TEST_RULES.new" 2>/dev/null || : > "$NWR_TEST_RULES.new"
      mv -f "$NWR_TEST_RULES.new" "$NWR_TEST_RULES"; echo "D $*" >> "$NWR_TEST_IPT_LOG"; exit 0 ;;
  *) exit 1 ;;
esac
SH
cat > "$tmp/bin/systemctl" <<'SH'
#!/bin/sh
echo "$*" >> "$NWR_TEST_SYSTEMCTL_LOG"
exit 0
SH
chmod 755 "$tmp/bin/"*

printf 'STEP=5\nRESTART_CARPLAY=1\nBT_OFF=0\n' > "$tmp/wireless.conf"
cat > "$tmp/root/proc/net/tcp" <<'OUT'
  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode
   0: 0101A8C0:1B58 00000000:0000 0A 00000000:00000000 00:00000000 00000000     0        0 100 1 0
OUT

export PATH="$tmp/bin:$PATH"
export NWR_ROOT_DIR="$tmp/root"
export NWR_TMP_DIR="$tmp/tmp"
export NWR_CARPLAY_WIRELESS_CONFIG="$tmp/wireless.conf"
export NWR_CP_LOOPS=1
export NWR_CP_NO_SLEEP=1
export NWR_TEST_AP_FILE="$tmp/ap"
export NWR_TEST_RULES="$tmp/iptables.rules"
export NWR_TEST_IPT_LOG="$tmp/iptables.log"
export NWR_TEST_SYSTEMCTL_LOG="$tmp/systemctl.log"

sh "$SCRIPT"

creds=$tmp/tmp/nwr_carplay_wireless.wifi
[ -f "$creds" ] || { echo "FAIL  credential file is written"; failed=$((failed + 1)); }
if [ -f "$creds" ]; then
  check "$(grep -qxF 'ssid=Test NAC' "$creds" && echo 1 || echo 0)" "ssid is stored"
  check "$(grep -qxF 'password=secret-pass' "$creds" && echo 1 || echo 0)" "password is stored"
  check "$(grep -qxF 'channel=6' "$creds" && echo 1 || echo 0)" "channel is stored"
  check "$(grep -qxF 'security=2' "$creds" && echo 1 || echo 0)" "security is stored"
  mode=$(ls -l "$creds" | awk '{print substr($1,2,9)}')
  check "$( [ "$mode" = 'rw-------' ] && echo 1 || echo 0 )" "credential file is root-only"
fi
check "$( [ "$(wc -l < "$tmp/iptables.log" | tr -d ' ')" = 4 ] && echo 1 || echo 0 )" "four firewall rules are added"
check "$(grep -q 'restart oip-pi-dipo.service' "$tmp/systemctl.log" && echo 1 || echo 0)" "the CarPlay service is restarted for the hotspot"
log=$tmp/tmp/nwr_carplay_wireless.log
if [ -f "$log" ]; then
  check "$(grep -q 'secret-pass' "$log" && echo 0 || echo 1)" "the log does not contain the passphrase"
  check "$(grep -q 'Test NAC' "$log" && echo 0 || echo 1)" "the log does not contain the SSID"
else
  echo "FAIL  watcher log is written"; failed=$((failed + 1))
fi

# Hotspot goes down: credentials and firewall rules are removed.
echo down > "$tmp/ap"
: > "$tmp/iptables.log"
rm -f "$tmp/systemctl.log"
sh "$SCRIPT"
check "$( [ ! -e "$creds" ] && echo 1 || echo 0 )" "credentials are removed when the hotspot is down"
check "$(grep -q '^D ' "$tmp/iptables.log" && echo 1 || echo 0)" "firewall rules are removed when the hotspot is down"

# --clean is safe when nothing is running.
sh "$SCRIPT" --clean

echo "$checks checks, $failed failed"
[ "$failed" = 0 ] || exit 1
