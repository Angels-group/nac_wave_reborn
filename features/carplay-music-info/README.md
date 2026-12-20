# carplay-music-info

The current track's **title, album and artist** on the instrument cluster's
media display.

This is a standalone feature: it shares no code and no data path with
`cluster-nav-mirror` or `carplay-cluster-video`.

## Status

Implemented and host-tested; builds and links for the ARM target. **Not run on
hardware.**

- `src/cluster_media_export.{h,cpp}` — builds the export signals for the
  cluster's media display (identifiers `18`/`19`/`20`, value = the raw UTF-8
  bytes). Needs neither D-Bus nor the target, so it is unit-tested on the host.
- `src/export_service_client.cpp` — sends them over the head unit's own export
  service (`com.contiautomotive.export`, method `SendSignals`) with GDBus,
  which the target already provides.
- `src/carplay_music_info.h` — the public C entry point,
  `carplay_music_info_send_basic_metadata(source_id, title, album, artist)`.
- `tests/cluster_media_export_test.cpp` — host-side unit tests.

Build commands are in `../../BUILDING.md`.

## How it works

The head unit's export service is the channel the cluster's media display is
fed from. A track's text is three signals: the title (`18`), the album (`19`)
and the artist (`20`), each carrying the raw UTF-8 of its value. The export
source identifier is a parameter; the default is `3`, the one the stock media
layer uses for a music device. `docs/DESIGN_NOTES.md` lists the identifiers and
the source-id mapping.

The cluster's media display on this firmware carries **text only**: the stock
exporter has no picture method and the export identifier set has no picture
entry. Album art on the head unit serves the main screen. See the design notes.

## What is not done

- The component that observes a track change and calls this API. The caller
  supplies the title, album and artist; the media layer holds the current
  track's metadata.
- Confirmation of the export source identifier on a car.
- Any hardware test.

## Credits

The idea for this feature comes from
[NAC UNCHAINED](https://github.com/iharkh/nac_unchained), branch
`cluster-modules-10-12` (its `10_CarPlay_Cluster_Info` and `12_CarPlay_Cover`
modules), which does the same thing on NAC Wave 4 by patching bytes at fixed
offsets in its programs. This feature is written from the intended behaviour
and the interfaces the head unit documents about itself, not from those
patches.
