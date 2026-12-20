// The two-state switch the system's own settings and drive screens use: two
// labels with the active one bold, a one pixel line under them and the
// indicator bar under the active side.
//
// Written from those screens' own definitions, so the page reads as part of the
// system rather than as an add-on: the same sizes, the same fonts, and the
// indicator in the theme's own switch colour.

import QtQuick 2.0

import UiKit 1.0

Item {
    id: control

    property bool checked: false

    signal clicked()

    implicitWidth: ScreenInfo.dpiPx(130)
    implicitHeight: ScreenInfo.dpiPx(40)

    // Width and height are what a plain Row reads, so they follow the implicit
    // sizes.
    width: implicitWidth
    height: implicitHeight

    Label {
        id: offLabel

        anchors.left: parent.left
        anchors.leftMargin: ScreenInfo.dpiPx(10)
        anchors.verticalCenter: parent.verticalCenter
        text: "OFF"
        font.bold: !control.checked
        font.family: Style.prUniverseAmbiance.font1
        font.pixelSize: Style.prUniverseAmbiance.fontSize20
        color: control.checked ? Style.prUniverseAmbiance.colorBtnSecondary
                               : Style.prUniverseAmbiance.colorBtn
    }

    Label {
        id: onLabel

        anchors.right: parent.right
        anchors.rightMargin: ScreenInfo.dpiPx(10)
        anchors.verticalCenter: parent.verticalCenter
        text: "ON"
        font.bold: control.checked
        font.family: Style.prUniverseAmbiance.font1
        font.pixelSize: Style.prUniverseAmbiance.fontSize20
        color: control.checked ? Style.prUniverseAmbiance.colorBtn
                               : Style.prUniverseAmbiance.colorBtnSecondary
    }

    Rectangle {
        anchors.top: offLabel.bottom
        width: parent.width
        height: ScreenInfo.dpiPx(1)
        color: Style.prUniverseAmbiance.toggleSwitchButtonColor

        Rectangle {
            x: control.checked ? width : 0
            anchors.top: parent.bottom
            height: ScreenInfo.dpiPx(10)
            width: parent.width / 2
            color: parent.color

            Behavior on x {
                NumberAnimation {
                    duration: Style.prUniverseAmbiance.timeIn40
                    easing.type: Easing.OutExpo
                }
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        onClicked: control.clicked()
    }
}
