// The reduced status bar shown while CarPlay is on top: the outside
// temperature on the left, the climate quick controls in the middle and the
// clock on the right.
//
// What is stock and what is ours:
//
//   * the cabin's air state -- recirculation, A/C or its maximum, the automatic
//     mode, the fan speed and where the air goes -- is the stock climate panel's
//     own rendering. It is shown here by loading the same group the stock strip
//     loads and cropping it to its pictograms, so those pictograms are exactly
//     the ones the unit draws, with the unit's own logic behind them. Nothing
//     about them is reimplemented or restyled.
//   * the cabin temperatures and their quick controls are ours: the stock panel
//     cannot be resized or re-laid out from outside, so the numbers are drawn
//     again (from the same climate service the stock panel reads) in narrower
//     cells, with the warmer / cooler buttons the stock strip does not have.
//   * the outside temperature and the clock are drawn from the platform's own
//     handlers -- the same ones the stock groups use -- at the size and place
//     the stock strip does not have: the reduced strip's temperature is redrawn
//     at the cabin size, and it carries no clock at all.
//
// The feature draws itself only while it is enabled; see "Enabling the bar" in
// docs/DESIGN_NOTES.md. While it is off, nothing here is shown and the stock
// elements are made visible again, so the bar is exactly as it was.

import QtQuick 2.0

import UiKit 1.0
import GenericServiceClientPlugin 1.0

Item {
    id: strip

    // ------------------------------------------------------------------
    // Enabling the bar
    //
    // Two plain text files, both holding "enabled=1" or "enabled=0":
    //
    //   /var/volatile/nwr/statusbar        the session state (memory only)
    //   /opt/nac_wave/config/statusbar     the configured default
    //
    // Both hold one line, "statusbar=1" or "statusbar=0". The session state
    // wins; the configured default is what the installer leaves behind (1 when
    // the feature is selected, 0 otherwise); neither file present means off.
    // QML can read files but cannot write them, so the writer is the tool's own
    // core service -- see the core feature's design notes.
    // ------------------------------------------------------------------

    property bool featureEnabled: false

    // The stock elements this bar stands in for while it is enabled. The host
    // that places this component hands them over (see "How it is meant to be
    // put in place" in the design notes); while the bar is off they are left
    // exactly as the stock screen set them up.
    property Item stockClimateSlot: null
    property Item stockTemperatureSlot: null

    readonly property string stateKey: "statusbar"
    readonly property string sessionStatePath: "/var/volatile/nwr/statusbar"
    readonly property string defaultStatePath: "/opt/nac_wave/config/statusbar"
    readonly property int statePollInterval: 2000

    function readKey(path, key) {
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
        var text = request.responseText || ""
        if (text.indexOf(key + "=1") !== -1) {
            return true
        }
        if (text.indexOf(key + "=0") !== -1) {
            return false
        }
        return undefined
    }

    function refreshEnabled() {
        var session = readKey(sessionStatePath, stateKey)
        if (session !== undefined) {
            featureEnabled = session
            return
        }
        var configured = readKey(defaultStatePath, stateKey)
        featureEnabled = (configured === undefined) ? false : configured
    }

    // Shows the stock elements again as soon as this bar steps back. Their
    // stock value is a plain true, so putting it back is the whole of it.
    function applyStockVisibility() {
        if (stockClimateSlot) {
            stockClimateSlot.visible = !featureEnabled
        }
        if (stockTemperatureSlot) {
            stockTemperatureSlot.visible = !featureEnabled
        }
    }

    Timer {
        interval: strip.statePollInterval
        running: true
        repeat: true
        onTriggered: strip.refreshEnabled()
    }

    // The host hands the two stock elements over after this component is
    // created, so the visibility is applied when they arrive as well.
    onStockClimateSlotChanged: applyStockVisibility()
    onStockTemperatureSlotChanged: applyStockVisibility()
    onFeatureEnabledChanged: applyStockVisibility()
    Component.onCompleted: {
        strip.refreshEnabled()
        strip.applyStockVisibility()
    }

    visible: featureEnabled
    implicitHeight: ScreenInfo.dpiPx(25)

    // ------------------------------------------------------------------
    // The cabin temperatures
    //
    // The same source the stock climate panel reads: the climate service, read
    // once when it becomes available and refreshed by its own change signals.
    // The values keep the service's meaning -- "-1" off, "0" minimum, "100"
    // maximum, otherwise the value itself.
    // ------------------------------------------------------------------

    property string temperatureLeft: "-1"
    property string temperatureRight: "-1"

    QMLGenericServiceClient {
        id: climateService

        Component.onCompleted: connectToService("ClimateHMIService",
                                                "continental.services.IClimateHMIService",
                                                1, 1, true)

        onSgnServiceAvailabilityChanged: {
            if (!isServiceAvailable) {
                return
            }
            service.initializeStructuredata()
            strip.temperatureLeft = service.getClimTempvalueFrontleft()
            strip.temperatureRight = service.getClimTempvalueFrontright()
        }
    }

    Connections {
        target: climateService.isServiceAvailable ? climateService.service : null

        onSgnClimvalueFrontleft: strip.temperatureLeft = Value
        onSgnClimvalueFrontright: strip.temperatureRight = Value
    }

    // A tap on a cabin temperature opens the climate screen, the way the stock
    // strip's own temperature does.
    function openClimateScreen() {
        if (climateService.isServiceAvailable) {
            climateService.service.sltShowClimateScreen(0)
        }
    }

    // ------------------------------------------------------------------
    // Geometry
    //
    // The stock strip's row is 100 px of outside temperature, 110 of navigation,
    // 60 of source, 320 of climate, 60 of notifications and 150 of time across
    // an 800 px bar. The climate panel is therefore the 320 px at 270..590, and
    // its middle -- the pictograms -- is the 190 px in the centre of that panel,
    // at 335..525.
    //
    // This bar keeps the pictograms exactly there: it crops the stock panel to
    // those 190 px and puts the temperatures and their buttons on either side.
    // ------------------------------------------------------------------

    readonly property int climatePanelOffset: ScreenInfo.dpiPx(30)  // 430 - 400
    readonly property int pictogramWidth: ScreenInfo.dpiPx(190)
    readonly property int blockGap: ScreenInfo.dpiPx(8)

    // ------------------------------------------------------------------
    // Outside temperature, left
    // ------------------------------------------------------------------

    Row {
        anchors.left: parent.left
        anchors.leftMargin: ScreenInfo.dpiPx(10)
        anchors.verticalCenter: parent.verticalCenter
        spacing: 0

        Label {
            id: outsideValue

            prContext: "HMI_2106"
            prText: temperatureHandler.isAvailable ? temperatureHandler.tempValue : ""
            visible: temperatureHandler.isAvailable
            color: Style.prUniverseAmbiance.colortime
            font.family: Style.prUniverseAmbiance.font3
            font.pixelSize: ScreenInfo.dpiPx(22)
        }

        Label {
            id: outsideUnit

            anchors.baseline: outsideValue.baseline
            prContext: "HMI_2106"
            prText: temperatureHandler.isFahrenheit ? "settings_1144_label_StatusLineTemperatureUnit.Fahrenheit"
                                                    : "settings_1144_label_StatusLineTemperatureUnit.Celsius"
            visible: temperatureHandler.isAvailable
            color: Style.prUniverseAmbiance.colortime
            font.family: Style.prUniverseAmbiance.font3
            font.pixelSize: ScreenInfo.dpiPx(11)
        }

        Item {
            width: ScreenInfo.dpiPx(6)
            height: 1
        }

        Image {
            anchors.verticalCenter: parent.verticalCenter
            width: ScreenInfo.dpiPx(15)
            height: ScreenInfo.dpiPx(15)
            source: configuration.prUniverseImagesSystemRepository
                    + configuration.prUniverseAmbiance.picto_tactile_repository
                    + "0310_H70Snow_tiny.png"
            visible: temperatureHandler.isIceWarning && temperatureHandler.isAvailable
        }
    }

    // ------------------------------------------------------------------
    // Clock, right
    // ------------------------------------------------------------------

    Label {
        anchors.right: parent.right
        anchors.rightMargin: ScreenInfo.dpiPx(10)
        anchors.verticalCenter: parent.verticalCenter
        prContext: "HMI_2106"
        prText: timeHandler.isTimeAvalaible ? "settings_1141_Label_StatusLineTime." + timeHandler.extension : ""
        prFormattedText: (timeHandler.extension === "PM") || (timeHandler.extension === "AMMidnight")
                         ? prTranslatedText.arg(timeHandler.minutes).arg(timeHandler.hours)
                         : prTranslatedText.arg(timeHandler.hours).arg(timeHandler.minutes)
        color: Style.prUniverseAmbiance.colortime
        font.family: Style.prUniverseAmbiance.font3
        font.pixelSize: ScreenInfo.dpiPx(22)
    }

    // ------------------------------------------------------------------
    // The climate row, centred on the stock climate panel
    //
    //   ^ 21 v  ·  [ the stock panel's pictograms ]  ·  ^ 21 v
    // ------------------------------------------------------------------

    Row {
        id: climateRow

        anchors.verticalCenter: parent.verticalCenter
        x: strip.width / 2 + strip.climatePanelOffset - width / 2
        spacing: 0

        TemperatureControl {
            driverZone: true
            zoneTemperature: strip.temperatureLeft
            onTemperatureTapped: strip.openClimateScreen()
        }

        Item {
            width: strip.blockGap
            height: 1
        }

        Item {
            width: ScreenInfo.dpiPx(3)
            height: strip.height

            DottedSeparator {}
        }

        Item {
            width: strip.blockGap
            height: 1
        }

        // The stock climate panel's own middle: the panel is loaded here as the
        // stock strip loads it, and cropped to its pictograms, so what is shown
        // in this 190 px is the unit's own rendering of the cabin's air state.
        Item {
            id: pictograms

            width: strip.pictogramWidth
            height: strip.height
            clip: true

            Loader {
                id: stockClimatePanel

                source: statusLineLogic.mGroupClimateSource

                onLoaded: {
                    var panelWidth = (item.width > 0) ? item.width : ScreenInfo.dpiPx(320)
                    item.x = -(panelWidth - strip.pictogramWidth) / 2
                    item.y = 0
                }
            }
        }

        Item {
            width: strip.blockGap
            height: 1
        }

        Item {
            width: ScreenInfo.dpiPx(3)
            height: strip.height

            DottedSeparator {}
        }

        Item {
            width: strip.blockGap
            height: 1
        }

        TemperatureControl {
            driverZone: false
            zoneTemperature: strip.temperatureRight
            onTemperatureTapped: strip.openClimateScreen()
        }
    }
}
