// One zone of the climate quick controls: the warmer chevron, the cabin
// temperature of that zone and the cooler chevron.
//
// The two chevrons are the stock climate pictograms, coloured to the two dot
// colours of the climate screen's temperature control (warm / cool) with a
// colour overlay, and drawn quieter than the number they flank. Press and hold
// repeats, because the press and the release are forwarded to the climate API
// as separate calls -- the same calls the climate screen makes.
//
// A tap on the number opens the climate screen, which is what the stock
// toolbar offers on its own temperature (the stock button that does it lives
// inside the climate panel's own group, and the group is shown here cropped to
// its pictograms -- see the design notes).

import QtQuick 2.0

import UiKit 1.0
import ClimateApi 1.0
import QtGraphicalEffects 1.0

Item {
    id: control

    // true for the driver's zone (the left one), false for the passenger's.
    property bool driverZone: true

    // The value the climate service reports for this zone: "-1" off,
    // "0" minimum, "100" maximum, otherwise the value itself.
    property string zoneTemperature: "-1"

    signal temperatureTapped()

    readonly property int buttonWidth: ScreenInfo.dpiPx(32)
    readonly property int valueWidth: ScreenInfo.dpiPx(36)
    readonly property int gap: ScreenInfo.dpiPx(6)
    readonly property int glyphWidth: ScreenInfo.dpiPx(26)
    readonly property int glyphHeight: ScreenInfo.dpiPx(14)   // 78 x 42 stock pictogram

    // The warm and the cool dot of the climate screen's own control.
    readonly property color warmColor: "#de0000"
    readonly property color coolColor: "#15bee9"

    readonly property string pictoRepository: configuration.prUniverseImagesSystemRepository
                                              + configuration.prUniverseAmbiance.image_repository

    implicitWidth: buttonWidth + gap + valueWidth + gap + buttonWidth
    implicitHeight: ScreenInfo.dpiPx(25)

    // Read by a Row, which uses width and height rather than the implicit ones.
    width: implicitWidth
    height: implicitHeight

    function pressType(pressed) {
        return pressed ? CommonTypes.PressType_Pressed : CommonTypes.PressType_UnPressed
    }

    // The cabin temperature, at the size the climate screen uses.
    Label {
        id: value

        x: control.buttonWidth + control.gap
        width: control.valueWidth
        height: control.height
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        visible: control.zoneTemperature !== "-1"
        prContext: "HMI_2106"
        prText: {
            if (control.zoneTemperature === "0") {
                return control.driverZone ? "climate_1003_Label_Z5TempAVG.Low"
                                          : "climate_1006_Label_Z5TempAVD.Low"
            }
            if (control.zoneTemperature === "100") {
                return control.driverZone ? "climate_1003_Label_Z5TempAVG.High"
                                          : "climate_1006_Label_Z5TempAVD.High"
            }
            return control.zoneTemperature
        }
        color: Style.prUniverseAmbiance.colorBtn
        font.family: Style.prUniverseAmbiance.font3
        font.pixelSize: ScreenInfo.dpiPx(22)

        MouseArea {
            anchors.fill: parent
            onClicked: control.temperatureTapped()
        }
    }

    // Warmer.
    Item {
        x: 0
        width: control.buttonWidth
        height: control.height

        Image {
            id: warmerGlyph

            anchors.centerIn: parent
            width: control.glyphWidth
            height: control.glyphHeight
            source: control.pictoRepository + "picto_clim_increment.png"
            visible: false
        }

        ColorOverlay {
            anchors.fill: warmerGlyph
            source: warmerGlyph
            color: control.warmColor
            opacity: 0.65
        }

        MouseArea {
            anchors.fill: parent
            onPressed: control.driverZone
                       ? ClimateApi.frontLeftTemperature.temperatureUp(control.pressType(true))
                       : ClimateApi.frontRightTemperature.temperatureUp(control.pressType(true))
            onReleased: control.driverZone
                        ? ClimateApi.frontLeftTemperature.temperatureUp(control.pressType(false))
                        : ClimateApi.frontRightTemperature.temperatureUp(control.pressType(false))
        }
    }

    // Cooler.
    Item {
        x: control.buttonWidth + control.gap + control.valueWidth + control.gap
        width: control.buttonWidth
        height: control.height

        Image {
            id: coolerGlyph

            anchors.centerIn: parent
            width: control.glyphWidth
            height: control.glyphHeight
            source: control.pictoRepository + "picto_clim_decrement.png"
            visible: false
        }

        ColorOverlay {
            anchors.fill: coolerGlyph
            source: coolerGlyph
            color: control.coolColor
            opacity: 0.65
        }

        MouseArea {
            anchors.fill: parent
            onPressed: control.driverZone
                       ? ClimateApi.frontLeftTemperature.temperatureDown(control.pressType(true))
                       : ClimateApi.frontRightTemperature.temperatureDown(control.pressType(true))
            onReleased: control.driverZone
                        ? ClimateApi.frontLeftTemperature.temperatureDown(control.pressType(false))
                        : ClimateApi.frontRightTemperature.temperatureDown(control.pressType(false))
        }
    }
}
