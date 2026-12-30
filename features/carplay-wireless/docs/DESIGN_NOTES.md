# Design notes: carplay-wireless

Beta status: the protocol pieces and the watcher are implemented and host
tested, but the whole chain still needs a car test.

This records what was found in the Wave 2 firmware (`21.08.87.32`), what was
built, and what remains a hypothesis.

## What the Wave 2 firmware already has

### CarPlay service and Cinemo

`oip-pi-dipo.service` runs `/usr/bin/conn_DigitalIPodOut`. It creates an
`ICinemoOption` object through `CinemoCreateConfig` and builds the CarPlay
receiver with `CinemoCreateCarPlay`. The stock option values in that binary
include:

- `CINEMO_OPTION_CARPLAY_SERVER_ENABLE` = `FALSE`
- `CINEMO_OPTION_CARPLAY_BONJOUR_DIRECT_LINK_NIC` = `usb0,usb1`
- `CINEMO_OPTION_CARPLAY_BONJOUR_NIC_FILTER` = `usb0,usb1`

`libNmeCarPlay.so` itself already contains the AirPlay receiver, Bonjour
registration and re-registration (`_airplay._tcp.`), session setup, the
`OnSessionDisableBluetooth` callback and the direct/regular link modes. Its
Bonjour/mDNS code is embedded (there is no separate `mdnsd.service` on this
firmware). The `ICinemoOption` interface has 18 vtable slots (`0x00`..`0x44`);
`SetOption` is slot 5 (`+0x14`). The hook replaces only the vtable pointer of
the returned object with a copy whose slot 5 applies the option policy,
leaving the object and all other methods untouched.

The C++ class also has other CarPlay properties (`CINEMO_CARPLAY_DEVICE_ID`,
`MODEL`, `MANUFACTURER`, `BLUETOOTH_ID`, `HEARTBEAT_TIMEOUT`, ...) which the
stock code already sets through `SetInfo`/`setPropertiesToCarPlayClient`.
The feature only overrides the two options above.

### Wi-Fi hotspot and firewall

The stock Wi-Fi service is `com.contiautomotive.WIFI.MgrService` on
`/com/contiautomotive/WIFI/WIFIObject`, interface
`com.contiautomotive.WIFIManager`. `ApReadConfig` returns the AP configuration
(channel, security, password, hidden flag and SSID); `wifimgr` starts
`hostapd` and `dnsmasq` on `unifi1`. The default firewall
(`/var/oip/iptables`) accepts CarPlay only on the USB interfaces, so the
watcher adds four rules for `unifi1`: INPUT and OUTPUT for TCP and UDP,
ports `1024:65535`. With root access on a bench those rules can look
unnecessary because the bench firewall opens everything; on a real unit they
are required.

The watcher reads the credentials from `ApReadConfig` first, and falls back to
the configuration file of the running `hostapd` (skipping EFS paths). The
credentials are stored in `/tmp/nwr_carplay_wireless.wifi` as `key=value`
lines, mode 0600:

```
ssid=...
password=...
channel=<0..255>
security=<0 none, 1 WEP, 2 WPA/WPA2, 3 WPA3 transition, 4 WPA3>
```

### Bluetooth iAP2 path

The Bluetooth stack `btsvc_main_9300` contains Apple's iAP/iAP2 RFCOMM UUID
and the CEA SPP UUID. `ovip-core-sadp-mdw.service` (Smart Apps Data Provider)
contains the Bluetooth iAP2 state machine and starts the Bluetooth iPod player
(the `bt-ipod-player` / `ipod-player -t bluetooth` path, with a PTY from
`libbt-spp`). That process links `libiap.so` and normally runs the iAP1/iAP2
transport without any CarPlay handover support.

The feature therefore has two preload targets for the same library:

- `mms.service` - the parent of the USB `ipod-player`; needed if the Bluetooth
  path is started from the multimedia service
- `ovip-core-sadp-mdw.service` - the SmartApps middleware that owns the
  Bluetooth iAP2 connection and starts the Bluetooth player

The library checks `/proc/self/comm` and `/proc/self/cmdline` and acts only in
an `ipod-player` whose command line mentions Bluetooth (or whose process name
starts with `bt-`). It hooks `open`, `read`, `write` and `close` and attaches
to the first PTY (`/dev/pts/*`, `/dev/tty*`, `/dev/rfcomm*`) opened by that
process. All other reads and writes pass through unchanged.

## iAP2 handover protocol

The handover uses these control messages:

| id | direction | meaning |
|---|---|---|
| `0x1D01` | accessory -> phone | IdentificationInformation |
| `0x1D02` | phone -> accessory | IdentificationAccepted |
| `0x5702` | phone -> accessory | RequestAccessoryWiFiConfigurationInformation |
| `0x5703` | accessory -> phone | AccessoryWiFiConfigurationInformation: param 1 SSID, 2 passphrase, 3 security type, 4 channel |
| `0x4E0E` | accessory -> phone | DeviceTransportIdentifierNotification (declared in the capability list) |

Our identification rewrite adds `0x5703` and `0x4E0E` to parameter 6
(messages sent by accessory), `0x5702` to parameter 7 (messages received), and
appends parameter 24 `WirelessCarPlayTransportComponent`:

```
param 24 group:
  0 id                       u16 = 1
  1 name                     string (SSID, or "NAC Wi-Fi")
  2 supports_iAP2_connection u8 = 1
  3 id (transport repeat)    u16 = 1
  4 supports_car_play        u8 = 1
  5 supports_iAP2_connection u8 = 1
```

Strings inside these TLVs are NUL-terminated, as in the wire vectors of the
open iAP2 implementations. The message lists are preserved, and IDs already
present are not duplicated.

Link frames are `0xFF 0x5A` packets with the 9-byte header. The hook learns
the control session from the link SYN packet (or from the first control
message). When `0x5702` arrives, it sets a pending reply. The next pure link
ACK from `libiap` is replaced by an ACK+data packet with `control=0x40`, the
same acknowledge number, the next sequence number and the `0x5703` message;
alternatively, if a data packet is sent first, `0x5703` is appended at its
message boundary without adding a link packet.

This works with `libiap`'s own link framing but is not an in-process `libiap`
patch. The outbound ACK-to-data conversion advances the wire sequence without
advancing `libiap`'s own sequence counter. If `libiap` sends another data
packet before the Bluetooth link closes, that packet will reuse the injected
sequence number. The normal wireless handover closes the Bluetooth iAP2 link
when the Wi-Fi CarPlay session starts, so the window is small, but this is a
known experimental limitation.

## Why not just use the stock Wi-Fi service to start the server

The Wi-Fi service only controls the hotspot. The CarPlay service is started
at boot and its Cinemo configuration is built once per process. The option
wrapper therefore changes the existing configuration path; the watcher only
provides the hotspot settings and network rules.

## Open items - needs a car test

1. Does setting `CINEMO_OPTION_CARPLAY_SERVER_ENABLE=TRUE` and adding `unifi1`
   to the Bonjour filter make `libNmeCarPlay.so` listen on the hotspot and
   register `_airplay._tcp.` there?
2. Does the Bluetooth `ipod-player` appear when the iPhone is paired and
   wireless CarPlay is enabled, or does the unit need an extra SDP/RFCOMM
   action? The Bluetooth stack already carries the Apple iAP UUID, but this
   has not been observed with a real phone.
3. Does the phone accept the extended identification and send `0x5702`? With
   `NWR_CARPLAY_WIRELESS_CPW_DEBUG=1` the mms/SmartApps journal will show the link
   up, the identification rewrite and the request.
4. Does the phone join the hotspot after `0x5703`, and does the CarPlay
   session then connect to TCP 7000 on `unifi1`?
5. Are audio, microphone/Siri and the cluster/secondary screen usable with
   this older Cinemo build, or do they need the device-id and audio-encoder
   fixes that newer firmware required?
6. Does turning Bluetooth off during an active Wi-Fi session help stability on
   this unit (the two radios share one chip)? This is left as config key
   `BT_OFF` for a later experiment.
