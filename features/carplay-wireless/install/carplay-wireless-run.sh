#!/bin/sh
# ============================================================================
# NacWave Reborn - wireless CarPlay watcher
#
# Keeps two things in step while the NAC is its own Wi-Fi hotspot (unifi1):
#   - /tmp/nwr_carplay_wireless.wifi: the SSID, passphrase, channel and
#     security type the Bluetooth iAP2 hook hands to the iPhone on 0x5703
#   - the IPv4 firewall rules that let the iPhone reach the CarPlay receiver
#     on the hotspot interface
#
# It never logs the SSID, passphrase or any other credential.  The file is
# root-only (0600) and is removed when the hotspot goes down or the service
# stops.
#
# Test hooks (environment only): NWR_ROOT_DIR, NWR_TMP_DIR, NWR_CP_LOOPS,
# NWR_CP_NO_SLEEP, NWR_CARPLAY_WIRELESS_CONFIG.
# ============================================================================

R=${NWR_ROOT_DIR:-}
T=${NWR_TMP_DIR:-/tmp}
CRED=$T/nwr_carplay_wireless.wifi
LOG=$T/nwr_carplay_wireless.log
MARK_RESTART=$T/nwr_carplay_wireless.restarted
CONF=${NWR_CARPLAY_WIRELESS_CONFIG:-/opt/nac_wave/config/carplay-wireless.conf}
LOOPS=${NWR_CP_LOOPS:-0}
export DBUS_SYSTEM_BUS_ADDRESS=${DBUS_SYSTEM_BUS_ADDRESS:-unix:path=/run/dbus/system_bus_socket}

STEP=5
BT_OFF=0
RESTART_CARPLAY=1
if [ -r "$CONF" ]; then
    while IFS= read -r line; do
        line=$(printf '%s' "$line" | tr -d '\r')
        case "$line" in ''|'#'*) continue ;; esac
        key=${line%%=*}
        val=${line#*=}
        case "$val" in ''|*[!0-9]*) continue ;; esac
        case "$key" in
            STEP) [ "$val" -ge 1 ] && [ "$val" -le 300 ] && STEP=$val ;;
            BT_OFF) [ "$val" -le 1 ] && BT_OFF=$val ;;
            RESTART_CARPLAY) [ "$val" -le 1 ] && RESTART_CARPLAY=$val ;;
        esac
    done < "$CONF"
fi

log() {
    if [ -f "$LOG" ] && [ "$(wc -c < "$LOG" 2>/dev/null || echo 0)" -gt 32768 ]; then
        tail -n 80 "$LOG" > "$LOG.new" 2>/dev/null && mv -f "$LOG.new" "$LOG"
    fi
    printf '%s %s\n' "$(date -u '+%H:%M:%S' 2>/dev/null || echo '--:--:--')" "$*" >> "$LOG" 2>/dev/null || true
}

ap_ready() {
    iwconfig unifi1 2>/dev/null | grep -q -E 'Mode[:=]Master' || return 1
    ifconfig unifi1 2>/dev/null | grep -q -E 'inet (addr:)?[0-9]' || return 1
    return 0
}

ap_channel() {
    f=$(iwconfig unifi1 2>/dev/null | sed -n 's/.*Frequency[:=]\([0-9.]*\) *GHz.*/\1/p' | head -n 1)
    awk -v f="${f:-0}" 'BEGIN {
        m = int(f * 1000 + 0.5)
        if (m == 2484) print 14
        else if (m >= 2412 && m <= 2472) print (m - 2407) / 5
        else print 0
    }'
}

hostapd_conf() {
    for d in "$R"/proc/[0-9]*; do
        [ -r "$d/comm" ] || continue
        read -r comm < "$d/comm" 2>/dev/null || continue
        [ "$comm" = hostapd ] || continue
        tr '\000' '\n' < "$d/cmdline" 2>/dev/null | grep '\.conf$' | tail -n 1
        return 0
    done
}

write_creds() { # ssid password channel security
    umask 077
    tmp=$CRED.new
    {
        printf 'ssid=%s\n' "$1"
        printf 'password=%s\n' "$2"
        printf 'channel=%s\n' "$3"
        printf 'security=%s\n' "$4"
    } > "$tmp" || { rm -f "$tmp"; return 1; }
    chmod 600 "$tmp" 2>/dev/null || true
    mv -f "$tmp" "$CRED" || { rm -f "$tmp"; return 1; }
    umask 022
    return 0
}

wifi_read() {
    ap_dump=$T/nwr_carplay_wireless_cp.ap
    dbus-send --system --print-reply --reply-timeout=3000 \
        --dest=com.contiautomotive.WIFI.MgrService \
        /com/contiautomotive/WIFI/WIFIObject \
        com.contiautomotive.WIFIManager.ApReadConfig 2>/dev/null |
        awk '$1 == "uint32" { print "u " $2 } $1 == "string" { s=$0; sub(/^[^"]*"/, "", s); sub(/"[^"]*$/, "", s); print "s " s }' \
        > "$ap_dump" 2>/dev/null
    if [ "$(sed -n '3s/^\(.\).*/\1/p' "$ap_dump" 2>/dev/null)" = s ] &&
       [ "$(sed -n '6s/^\(.\).*/\1/p' "$ap_dump" 2>/dev/null)" = s ]; then
        chan=$(sed -n '1s/^u //p' "$ap_dump")
        sec=$(sed -n '2s/^u //p' "$ap_dump")
        pass=$(sed -n '3s/^s //p' "$ap_dump")
        ssid=$(sed -n '6s/^s //p' "$ap_dump")
        from="wifi service"
    else
        hconf=$(hostapd_conf)
        case "$hconf" in */efs/*|*efsBkp*|*.efs*) hconf= ;; esac
        if [ -n "$hconf" ] && [ -r "$R$hconf" ] && grep -q '^ssid=.' "$R$hconf"; then
            ssid=$(sed -n 's/^ssid=//p' "$R$hconf" | head -n 1)
            pass=$(sed -n 's/^wpa_passphrase=//p' "$R$hconf" | head -n 1)
            chan=$(sed -n 's/^channel=\([0-9]*\).*/\1/p' "$R$hconf" | head -n 1)
            wpa=$(sed -n 's/^wpa=\([0-9]*\).*/\1/p' "$R$hconf" | head -n 1)
            if [ "${wpa:-0}" != 0 ]; then sec=2
            elif grep -q '^wep_key' "$R$hconf"; then sec=1
            else sec=0
            fi
            from="running hostapd"
        else
            rm -f "$ap_dump"
            return 1
        fi
    fi
    rm -f "$ap_dump"
    [ "${chan:-0}" = 0 ] && chan=$(ap_channel)
    [ -n "$ssid" ] && [ -n "$pass" ] || return 1
    [ -n "$chan" ] || chan=6
    [ -n "$sec" ] || sec=2
    write_creds "$ssid" "$pass" "$chan" "$sec" || return 1
    log "hotspot credentials stored from $from: ssid ${#ssid} chars, password ${#pass} chars, channel $chan, security $sec"
    return 0
}

ipt() {
    iptables -w "$@" 2>/dev/null || iptables "$@" 2>/dev/null
}

fw_rule() {
    case "$1" in
    1) echo 'INPUT -i unifi1 -p tcp --sport 1024:65535 --dport 1024:65535 -j ACCEPT' ;;
    2) echo 'INPUT -i unifi1 -p udp --sport 1024:65535 --dport 1024:65535 -j ACCEPT' ;;
    3) echo 'OUTPUT -o unifi1 -p tcp --sport 1024:65535 --dport 1024:65535 -j ACCEPT' ;;
    4) echo 'OUTPUT -o unifi1 -p udp --sport 1024:65535 --dport 1024:65535 -j ACCEPT' ;;
    esac
}

fw_on() {
    bad=0
    for n in 1 2 3 4; do
        rule=$(fw_rule $n)
        # shellcheck disable=SC2086
        ipt -C $rule && continue
        # shellcheck disable=SC2086
        ipt -A $rule || bad=1
    done
    if [ "$bad" = 1 ]; then
        [ "$FW_SAID" = bad ] || log "!! could not add all CarPlay firewall rules for unifi1"
        FW_SAID=bad
        FW_UP=1
    elif [ "$FW_UP" != 1 ]; then
        log "CarPlay firewall rules added for unifi1"
        FW_SAID=ok
        FW_UP=1
    fi
}

fw_off() {
    for n in 1 2 3 4; do
        rule=$(fw_rule $n)
        k=0
        while [ "$k" -lt 5 ]; do
            # shellcheck disable=SC2086
            ipt -C $rule || break
            # shellcheck disable=SC2086
            ipt -D $rule || break
            k=$((k + 1))
        done
    done
    FW_UP=0
    FW_SAID=""
}

carplay_active() {
    awk '$1 != "sl" { n = split($2, a, ":"); if (a[n] == "1B58" && $4 == "01") c++ }
         END { print c + 0 }' "$R/proc/net/tcp" "$R/proc/net/tcp6" 2>/dev/null | grep -q -v '^0$'
}

restart_carplay_once() {
    [ "$RESTART_CARPLAY" = 1 ] || return 0
    [ -e "$MARK_RESTART" ] && return 0
    carplay_active && return 0
    systemctl is-active --quiet oip-pi-dipo.service 2>/dev/null || return 0
    : > "$MARK_RESTART"
    if systemctl restart oip-pi-dipo.service 2>/dev/null; then
        log "CarPlay service restarted for the hotspot"
    else
        log "!! CarPlay service restart failed"
    fi
}

cleanup() {
    if [ "${NWR_CP_LOOPS:-0}" -gt 0 ] && [ "${NWR_CP_CLEAN:-0}" != 1 ]; then
        return 0
    fi
    fw_off
    rm -f "$CRED" "$CRED.new" "$T/nwr_carplay_wireless_cp.ap" "$MARK_RESTART"
}

if [ "${1:-}" = "--clean" ]; then
    NWR_CP_CLEAN=1
    cleanup
    exit 0
fi

FW_UP=0
FW_SAID=""
trap cleanup EXIT INT TERM
log "started: step ${STEP}s, restart CarPlay ${RESTART_CARPLAY}"

n=0
if [ "$BT_OFF" = 1 ]; then
    log "BT_OFF is reserved for a later test and is not applied"
fi
while :; do
    n=$((n + 1))
    if ap_ready; then
        if wifi_read; then
            fw_on
            restart_carplay_once
        else
            [ "$FW_SAID" = nocred ] || log "!! hotspot is up but its credentials are not available"
            FW_SAID=nocred
        fi
    else
        if [ "$FW_UP" = 1 ]; then
            log "hotspot is down: removing credentials and firewall rules"
        fi
        fw_off
        rm -f "$CRED" "$MARK_RESTART"
    fi
    if [ "$LOOPS" -gt 0 ] && [ "$n" -ge "$LOOPS" ]; then
        break
    fi
    [ "${NWR_CP_NO_SLEEP:-0}" = 1 ] || sleep "$STEP"
done
exit 0
