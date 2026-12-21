// The versions view of the core page: what the information mark of the "NWR
// version" row opens.
//
// It lists the core and every installed feature with the version the
// installation recorded for it, so a mismatch — the core not updated while a
// feature was — can be read straight off the screen. The list comes from
// /opt/nac_wave/config/versions, which the installation writes as one line per
// feature: a key, a display name and the version, tab-separated.
//
// The rows have the shape of the page's own rows, so the view reads as the same
// page with different contents rather than as a different screen.

import QtQuick 2.0

import UiKit 1.0

Item {
    id: list

    // What the installation recorded, in the order the file has it: the core
    // first, then the features that were installed.
    property var entries: []

    readonly property string versionsPath: "/opt/nac_wave/config/versions"

    function readFile(path) {
        var request = new XMLHttpRequest()
        try {
            request.open("GET", "file://" + path, false)
            request.send(null)
        } catch (error) {
            return undefined
        }
        if (request.status !== 0 && request.status !== 200) {
            return undefined
        }
        return request.responseText || ""
    }

    // Reads "<key>\t<name>\t<version>" lines. A file that is not there, or a
    // line that does not have all three fields, is left out; with nothing at
    // all to show the view still says so instead of being empty.
    function refresh() {
        var result = []
        var text = readFile(versionsPath)
        if (text !== undefined) {
            var lines = text.split("\n")
            for (var i = 0; i < lines.length; ++i) {
                var line = lines[i].replace(/^\s+|\s+$/g, "")
                if (line.length === 0) {
                    continue
                }
                var parts = line.split("\t")
                if (parts.length < 3) {
                    continue
                }
                result.push({ label: parts[1], version: parts[2] })
            }
        }
        if (result.length === 0) {
            result.push({ label: "NWR version", version: "unknown" })
        }
        entries = result
    }

    Column {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        Repeater {
            model: list.entries

            NwrSettingsRow {
                width: list.width
                label: modelData.label

                Label {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.rightMargin: ScreenInfo.dpiPx(10)
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData.version
                    horizontalAlignment: Text.AlignRight
                    elide: Text.ElideRight
                    color: Style.prUniverseAmbiance.colortime
                    font.family: Style.prUniverseAmbiance.font1
                    font.pixelSize: Style.prUniverseAmbiance.fontSize20
                }
            }
        }
    }
}
