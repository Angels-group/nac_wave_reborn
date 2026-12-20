# carplay-music-info — design notes

## What this is

The current track's title, album and artist on the instrument cluster's media
display. Standalone: it shares no code and no data path with
`cluster-nav-mirror` or `carplay-cluster-video`.

## Where the text goes

The head unit exposes an export component as a system D-Bus service. Media
sources push short values into it; the cluster's media display is fed from
those values.

| | |
|---|---|
| bus | `com.contiautomotive.export` |
| object path | `/com/contiautomotive/export` |
| interface | `com.contiautomotive.export.IExportComponent` |
| method | `SendSignals(ESourceID, QList<Signal>)` |
| D-Bus signature | `ia(iay)` |

A `Signal` is an int32 identifier followed by a byte array. For text the byte
array is the raw UTF-8 of the value, with no length prefix and no terminator;
the array's length is the string's length. The service registers
`ESourceID`, `ESignalID`, `Signal` and `QList<Signal>` as custom D-Bus types
and marshals them with its own helpers. The service's generated code carries
the string `(i@a(iay))`, the GVariant form of the same signature.

### Export signal identifiers

| id | name | value |
|---|---|---|
| 8 | `SIG_ID_EXP_NOM_TEXTE_AUDIO` | the audio source's own name |
| 11 | `SIG_ID_EXP_MEDIA` | first media text line |
| 17 | `SIG_ID_EXP_MEDIA_2` | second media text line |
| 18 | `SIG_ID_EXP_TITRE_PLAGE_COURANTE` | the current track's title |
| 19 | `SIG_ID_EXP_ALBUM_COURANT` | the current album |
| 20 | `SIG_ID_EXP_ARTISTE_COURANT` | the current artist |
| 21 | `SIG_ID_EXP_NOM_FICHIER_COURANT` | the current file name |
| 15 / 16 | `SIG_ID_EXP_NUMERO_DE_PLAGE` / `SIG_ID_EXP_NB_PLAGES_TOTAL` | track number / total |
| 22 | `SIG_ID_EXP_TEXTE_PSNAME` | the radio's RDS PS text |

The radio and CD ids (`0`–`7`, `9`, `10`, `12`–`14`) and the rest up to
`SIG_ID_EXP_MAX` at `24` are in the same set; an identifier the display does
not know is reported as an invalid signal id.

This feature sends `18`, `19` and `20`, in that order, with empty values for
fields the track does not have.

## The export source identifier

The stock media layer chooses the export source id in
`ServiceAdapt::ExportComponentAdapter::getSourceID(EDeviceType, ESourceType)`:

| device type | primary source | secondary source |
|---|---|---|
| `1`, `5` | `3` | `12` |
| `11` | `5` | `13` |
| `9` | `4` | — |
| `4` | `7` | — |
| `3` | `6` | — |
| `6`, `7`, `10` | `2` | `2` |
| anything else | `27` (invalid) | — |

`kExportSourceIdMusicDevice` is `3`, the id this function returns for device
types `1` and `5` with the primary source type. The source id is a parameter
of the sender rather than a constant inside it, because which id a given
cluster accepts is confirmed on the car.

## The cluster's media display carries text only on this firmware

The cluster exporter `ServiceAdapt::StatusExporters::SecondaryDisplay` exposes
text and state only:

    setBasicMetadata, setConnectedDevice, setTrackListInfo,
    setListError, setListFormat, setListLoading,
    _setCurrentTrack, _setTotalTrackCount, _sendData

`setAlbumCover` does not appear anywhere in the firmware, and the
`SIG_ID_EXP_*` identifier set has no picture entry. Album art exists on the
head unit but serves the main screen only (`MMSPlayerAdapter::GetArtwork`,
`MMSCasAdapter::getAlbumArtImageFromFolder`, `PictureFile`).

So the phone's title, album and artist can be reproduced on the cluster with
the firmware's own signal channel; a picture cannot ride it, and this feature
does not attempt one.

## What this feature does not do

- It is not navigation: it does not touch the CarPlay video session, the map,
  or the cluster's navigation widget.
- It writes nothing to disk and performs no NAND write.

## Building

One shared object, from two sources. It links the head unit's own glib and gio
(the D-Bus call); the signal-building half needs neither.

```
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -O2 \
  -I<glib headers> -c src/cluster_media_export.cpp
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -O2 \
  -I<glib headers> -I<gio headers> -c src/export_service_client.cpp
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -shared -O2 -s <objects> \
  -L<dir with libglib-2.0.so and libgio-2.0.so> -lglib-2.0 -lgio-2.0 \
  -o carplay_music_info.so
```

The target triple's float ABI matters: the Wave 2 firmware is soft-float
(`gnueabi`), and every binary in its root filesystem is built for it. A
hard-float (`gnueabihf`) build links cleanly against the same libraries and
targets the wrong ABI. `BUILDING.md` has the check.

The pure half is host-testable:

```
c++ -std=c++17 -Wall -Wextra -O2 \
  src/cluster_media_export.cpp tests/cluster_media_export_test.cpp \
  -o /tmp/cmi_media && /tmp/cmi_media
```

## Open items

1. **The export source id a given cluster accepts.** The default is the one
   `getSourceID` uses for the music-device types; confirm on the car.
2. **Who calls the API.** The caller supplies the title, album and artist. The
   component that observes a track change in the media layer and calls
   `carplay_music_info_send_basic_metadata` is not built.
3. **Whether the stock media layer already sends a CarPlay phone's metadata.**
   It has a CarPlay device type and an export adapter per device and source;
   whether the metadata reaches `SendSignals` under the music-device id without
   this feature's help is observed on the car.
4. **No hardware test.** Nothing here has run on a NAC.

## Provenance

Written from the interfaces the head unit documents about itself: the export
service's own descriptors and D-Bus activation files, and the exported method
names of its libraries. The idea for this feature comes from NAC UNCHAINED's
`cluster-modules-10-12` branch (https://github.com/iharkh/nac_unchained),
which does the same thing on Wave 4 by patching bytes at fixed offsets; this
feature is written from the intended behaviour instead.
