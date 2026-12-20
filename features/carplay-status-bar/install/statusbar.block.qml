    // >>> NWR carplay-status-bar
    // Our reduced bar over the strip. It draws itself only while the feature is
    // switched on from the tool's core page; while it is off, the stock groups
    // of this screen stay exactly as they are. It is handed the two stock
    // elements it stands in for, so that it can hide them while it is on screen
    // and put them back the moment it is not -- the stock value of both is a
    // plain true, so putting it back is the whole of it.
    Loader {
        id: nwrStatusBar

        anchors.fill: parent
        z: 10
        source: "nwr/CarPlayStatusBar.qml"

        onLoaded: {
            item.stockClimateSlot = common_1302_Group_Climate
            item.stockTemperatureSlot = settings_0002_Group_OutsideTemperature
        }
    }
    // <<< NWR carplay-status-bar
