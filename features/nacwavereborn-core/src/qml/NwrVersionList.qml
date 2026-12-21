// The versions view of the core page: what the information mark of the "NWR
// version" row opens.
//
// It lists the core and every installed feature with the version the
// installation recorded for it, so a mismatch — the core not updated while a
// feature was — can be read straight off the screen. The list comes from
// /opt/nac_wave/config/versions, which the installation writes as one line per
// feature: a key, a display name and the version, tab-separated.
//
// The rows have the shape of the page's own rows. Because the tool gains
// features over time the list can be longer than the screen, so it scrolls the
// way the system's own lists do: the up/down arrows at the right (the same
// SpinnerButtons the Drive app's list uses) and the thin scroll indicator on
// the far right. Both are shown only while the list is actually longer than the
// view; their column stays reserved either way, as it does in the Drive list.

import QtQuick 2.0

import UiKit 1.0

Item {
    id: list

    // What the installation recorded, in the order the file has it: the core
    // first, then the features that were installed.
    property var entries: []

    // The last content read, as a single string. The page re-reads the file
    // every couple of seconds; keeping this lets refresh() leave the list (and
    // the reader's scroll position) alone while nothing has changed.
    property string entriesKey: ""

    readonly property string versionsPath: "/opt/nac_wave/config/versions"
    readonly property int rowHeight: ScreenInfo.dpiPx(85)
    readonly property int scrollStep: rowHeight

    // True only while the entries do not all fit; the arrows and the
    // indicator are shown then.
    readonly property bool scrollable: view.contentHeight > view.height + 1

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
    // all to show the view still says so instead of being empty. The list is
    // only replaced when its content changed, so the timer that re-reads the
    // file cannot pull the reader back to the top.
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

        var key = ""
        for (var j = 0; j < result.length; ++j) {
            key += result[j].label + "\t" + result[j].version + "\n"
        }
        if (key === entriesKey) {
            return
        }
        entriesKey = key
        entries = result
    }

    // Back to the top; the page calls this when the view is opened.
    function resetScroll() {
        view.contentY = 0
    }

    ListView {
        id: view

        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: spinnerButtons.left
        anchors.rightMargin: ScreenInfo.dpiPx(10)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: list.entries

        delegate: NwrSettingsRow {
            width: view.width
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

    // The system's own up/down arrows, as the Drive app's list uses them.
    SpinnerButtons {
        id: spinnerButtons

        visible: list.scrollable
        height: parent.height - ScreenInfo.dpiPx(40)
        anchors.verticalCenter: parent.verticalCenter
        anchors.right: scrollIndicator.left
        anchors.rightMargin: ScreenInfo.dpiPx(10)

        onIncrease: view.contentY = Math.max(0, Math.min(view.contentY + list.scrollStep,
                                                          view.contentHeight - view.height))
        onDecrease: view.contentY = Math.max(0, view.contentY - list.scrollStep)
    }

    Rectangle {
        id: scrollIndicator

        width: ScreenInfo.dpiPx(4)
        height: view.height
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        color: Style.prUniverseAmbiance.colorLineSecondary
        visible: list.scrollable

        Rectangle {
            color: Style.prUniverseAmbiance.colorBtnFocus
            width: parent.width
            height: view.visibleArea.heightRatio * parent.height
            y: view.visibleArea.yPosition * parent.height
        }
    }
}
