    // >>> NWR nacwavereborn-core (page)
    // The tool's page, over the screen that opened it. The entry in the row of
    // the Connected Apps tab shows it, and the page's own back arrow asks to be
    // hidden again -- which is what its closeRequested() is for. The component
    // is loaded when it is first needed.
    Loader {
        id: nwrPage

        anchors.fill: parent
        z: 50
        active: false
        source: "nwr/NwrSettingsPage.qml"

        function show() { active = true }
        function hide() { active = false }

        onLoaded: item.closeRequested.connect(nwrPage.hide)
    }
    // <<< NWR nacwavereborn-core (page)
