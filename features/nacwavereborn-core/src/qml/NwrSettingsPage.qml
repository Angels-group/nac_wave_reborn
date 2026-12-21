// The tool's own page: one row per installed feature that has something to
// switch, and the version. It is the screen the NacWave Reborn entry of the
// Connected Apps screen opens, and the place every feature of the tool is
// switched and configured from.
//
// The rows come from what is installed: the installation writes the list of
// what it put in place to /opt/nac_wave/config/features, and a feature that is
// not in that list contributes no row at all — a switch for something that is
// not installed would have nothing to switch. A feature whose only place is the
// cluster (the track text, for instance) has no switch of its own and so no row
// either; it is in the list, it just has nothing to show here.
//
// The last row is the version: the row carries no number, only the "i" mark,
// and tapping the row (or the mark) shows the versions view — the core and
// every installed feature with the version the installation recorded for each,
// so a mismatch between them can be read off the screen. The same page frame is
// reused, with the title and the content changing, and the back arrow returns
// from the versions to the rows.
//
// It is a secondary screen, so it carries the system's own way out: the back
// arrow of the top bar, the title next to it, and the same close the stock
// secondary screens use. Whatever shows the page decides what closing means —
// when it is shown as its own screen the platform handles it, and when it is
// shown over the screen that opened it, the host hides it on closeRequested().

import QtQuick 2.0

import UiKit 1.0

SecondaryScreen {
    id: page

    context: "NACWAVEREBORN"
    title: page.showingVersions ? "NWR version" : "NacWave Reborn"

    // The two views of the same page: the rows, and the versions the last row
    // opens. The back arrow goes from the versions back to the rows, and only
    // then asks the host to close the page.
    property bool showingVersions: false

    // Raised when the back arrow is pressed. The host decides what to do with
    // it; the platform's own close is not used, so the page works both as a
    // screen of its own and as something shown over another screen.
    signal closeRequested()

    closeInterceptor: function() {
        if (page.showingVersions) {
            page.showingVersions = false
            return false
        }
        page.closeRequested()
        return false
    }

    // The state of the tool's features, and the files it reads.
    NwrState {
        id: state
    }

    readonly property string featuresPath: "/opt/nac_wave/config/features"
    readonly property int refreshInterval: 2000

    // What is installed, in the order the rows appear, and what each switch
    // shows right now. A feature with nothing to switch stays out of both.
    property var featureRows: []
    property var featureStates: ({})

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

    function readFeatures() {
        var rows = []
        var text = readFile(featuresPath)
        if (text !== undefined) {
            var lines = text.split("\n")
            for (var i = 0; i < lines.length; ++i) {
                var name = lines[i].replace(/[^0-9A-Za-z-]/g, "")
                // A feature that is installed and has something to switch.
                if (name === "carplay-status-bar") {
                    rows.push({ key: "statusbar", label: "CarPlay new statusbar" })
                } else if (name === "startstop-disable") {
                    rows.push({ key: "startstop", label: "Auto disable Start-Stop" })
                } else if (name === "comfort-warmup") {
                    rows.push({ key: "warmup", label: "Comfort warm-up" })
                }
            }
        }
        featureRows = rows
    }

    function refresh() {
        var states = ({})
        for (var i = 0; i < featureRows.length; ++i) {
            states[featureRows[i].key] = state.enabled(featureRows[i].key)
        }
        featureStates = states
    }

    function isOn(key) {
        return featureStates[key] === true
    }

    // Only moves when the write was accepted: with the core service not
    // running, the switch says so by staying where it is.
    function toggle(key) {
        var next = !isOn(key)
        if (!state.setEnabled(key, next)) {
            return
        }
        var states = featureStates
        states[key] = next
        featureStates = states
    }

    function showVersions() {
        versions.refresh()
        page.showingVersions = true
        versions.resetScroll()
    }

    Component.onCompleted: {
        page.readFeatures()
        page.refresh()
    }

    Timer {
        interval: page.refreshInterval
        running: true
        repeat: true
        onTriggered: {
            page.readFeatures()
            page.refresh()
            if (page.showingVersions) {
                versions.refresh()
            }
        }
    }

    Column {
        visible: !page.showingVersions
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        Repeater {
            model: page.featureRows

            NwrSettingsRow {
                width: page.width
                label: modelData.label

                NwrOffOnSwitch {
                    checked: page.isOn(modelData.key)
                    onClicked: page.toggle(modelData.key)
                }
            }
        }

        // The version row carries no number: the mark opens the versions view,
        // and so does the name itself.
        NwrSettingsRow {
            width: page.width
            label: "NWR version"
            onClicked: page.showVersions()

            NwrInfoButton {
                onClicked: page.showVersions()
            }
        }
    }

    // The versions view, drawn over the same page frame: shown when the last
    // row is opened, hidden again by the back arrow.
    NwrVersionList {
        id: versions

        visible: page.showingVersions
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
    }
}
