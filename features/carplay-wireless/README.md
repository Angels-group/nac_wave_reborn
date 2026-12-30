# carplay-wireless

CarPlay without a cable: the iPhone joins the NAC's own Wi-Fi hotspot and
opens its CarPlay session over Wi-Fi while the boot/handover runs over the
existing Bluetooth iAP2 link.

Status: **beta, not yet run on a car.** The pieces are written from the
behaviour of this firmware (`21.08.87.32`) and from the open iAP2 protocol.

The feature is listed in the installation menu but is **off by default**. It
is not part of `--all`; choose it with
`./install.sh --features "... carplay-wireless"` or add `--beta`.

## Open items

- **A car test is still needed.** Every step that depends on the phone, on the
  Bluetooth stack or on the closed Cinemo receiver has to be confirmed on real
  hardware. The hardware checklist and the points to watch are below and in
  `docs/DESIGN_NOTES.md`.
- The 0x5703 send path can collide with the next outgoing data sequence; see
  the design notes.
- Audio, microphone and Siri are not covered by this first version.
- `BT_OFF` is reserved and not applied.

## What it does

The stock CarPlay service already contains an AirPlay receiver, Bonjour and
the Bluetooth handshake code, but it is configured for the wired USB link
only. The feature changes that in three small pieces:

- `nwr_carplay_wireless_dipo.so` (loaded into `oip-pi-dipo.service`) wraps the Cinemo
  option object and changes two options at creation: the AirPlay server is
  enabled and the hotspot interface `unifi1` is added to the Bonjour
  interface list
- `nwr_carplay_wireless_cpw.so` (loaded into the multimedia and SmartApps processes,
  so the Bluetooth `ipod-player` child inherits it) watches the Bluetooth iAP2
  link, extends the accessory identification with the wireless CarPlay
  transport component and answers the iPhone's Wi-Fi configuration request
  (`0x5702`) with the hotspot credentials (`0x5703`)
- `carplay-wireless-run.sh` (started by `nwr-carplay-wireless.service`) reads
  the hotspot SSID, passphrase, channel and security from the stock Wi-Fi
  service (or the running `hostapd` configuration), writes them root-only to
  `/tmp/nwr_carplay_wireless.wifi`, keeps the four IPv4 firewall rules for
  `unifi1` and restarts the CarPlay service once when the hotspot comes up

Nothing is written into a stock file of the unit. The hooks are installed
through own systemd drop-ins and libraries under `/opt/nac_wave`.

## Requirements and first try

1. Install the feature with `./install.sh --features "... carplay-wireless"`
   and reboot (or start the installed services by hand).
2. On the NAC, switch on its Wi-Fi hotspot in the menu. The feature does not
   create the hotspot and does not change the Wi-Fi settings; it reads what
   the stock Wi-Fi service has.
3. Pair the iPhone with the NAC over Bluetooth and make sure its Bluetooth is
   connected before trying CarPlay.
4. On the iPhone open the CarPlay / wireless CarPlay prompt for the NAC. The
   iPhone should receive the hotspot credentials over the Bluetooth iAP2
   link, join the hotspot and connect to TCP 7000 of the NAC.

The NAC hotspot is 2.4 GHz only. Its channel and security are whatever the
stock Wi-Fi menu has configured.

## Settings

`/opt/nac_wave/config/carplay-wireless.conf`:

| key | default | meaning |
|---|---|---|
| `STEP` | `5` | seconds between watcher looks |
| `RESTART_CARPLAY` | `1` | restart `oip-pi-dipo.service` once per hotspot start, when no CarPlay connection is active, so Bonjour sees `unifi1` |
| `BT_OFF` | `0` | reserved for switching the NAC Bluetooth off during an active Wi-Fi session; not applied yet |

The file is created with defaults on installation and is kept across updates.

## Logs and checks

```sh
journalctl -u nwr-carplay-wireless | tail -50   # watcher state, no credentials
journalctl -u oip-pi-dipo | grep nwr-carplay-wireless   # needs NWR_CARPLAY_WIRELESS_DIPO_DEBUG=1 to log
journalctl -u mms | grep nwr-carplay-wireless           # needs NWR_CARPLAY_WIRELESS_CPW_DEBUG=1 to log
cat /tmp/nwr_carplay_wireless.log
ls -l /tmp/nwr_carplay_wireless.wifi             # should be 0600 after the hotspot is up
```

The credential file is never printed by the watcher or by the hooks; the
watcher log records only the lengths, channel and security type.

Debug logging is opt-in and can be enabled by adding
`Environment=NWR_CARPLAY_WIRELESS_DIPO_DEBUG=1` to the dipo drop-in or
`Environment=NWR_CARPLAY_WIRELESS_CPW_DEBUG=1` to the mms/SmartApps drop-in.

## Car test checklist

- With the hotspot up and the phone paired, check the dipo log says the config
  object was wrapped and the two options were overridden.
- Check the iAP2 hook sees the link, extends the identification and answers
  `0x5702` with `0x5703`.
- Check the phone joins the hotspot and opens TCP 7000 on `unifi1`.
- Check picture, sound, Siri and a reconnect after a session drop.

## Known limits

- The Cinemo option wrapper assumes the `ICinemoOption` vtable layout of this
  firmware (`CinemoCreateConfig` returns the object and slot `0x14` is
  `SetOption`). If the layout differs, the hook logs a warning and changes
  nothing.
- The AirPlay server enable and NIC filter options are the stock options
  whose values were found in `conn_DigitalIPodOut` (`FALSE` and `usb0,usb1`);
  no car has yet confirmed that enabling them is enough for this Cinemo
  version to register on `unifi1`.
- On the Bluetooth side the hook is a transport-level iAP2 observer/rewriter,
  not an in-process `libiap` patch. It rewrites the identification packet
  inside its existing link frame and turns the link ACK for `0x5702` into an
  ACK+data frame carrying `0x5703`. If `libiap` sends another data packet
  before the Bluetooth link is torn down, its outgoing sequence can collide
  with the injected frame. This is the first place to look if the handover
  works once but fails later.
- Audio and microphone fixes that later firmware needed for wireless CarPlay
  are not implemented. If picture works but sound or Siri does not, those
  paths are the next place to look.
- The watcher does not turn Bluetooth off during a Wi-Fi session by default
  (the Wi-Fi and Bluetooth radios share one chip).
- No real iPhone, no real NAC and no real hotspot were used to test any of
  this.
