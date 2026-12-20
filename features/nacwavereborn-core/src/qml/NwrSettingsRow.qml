// One row of the core page, in the shape the system's own list rows have: the
// name on the left, whatever the entry needs on the right, and a one pixel
// separator at the bottom of the row.
//
// The right side is the row's default content, so an entry is written as
//
//   NwrSettingsRow {
//       label: "CarPlay new statusbar"
//       NwrOffOnSwitch { ... }
//   }
//
// Every entry the page gains later uses the same row.

import QtQuick 2.0

import UiKit 1.0

Item {
    id: row

    property string label: ""

    default property alias rightContent: slot.data

    readonly property int rightSlotWidth: ScreenInfo.dpiPx(130)
    readonly property int rightSlotMargin: ScreenInfo.dpiPx(20)

    implicitHeight: ScreenInfo.dpiPx(85)
    height: implicitHeight

    Label {
        anchors.left: parent.left
        anchors.leftMargin: ScreenInfo.dpiPx(20)
        anchors.right: slot.left
        anchors.rightMargin: ScreenInfo.dpiPx(20)
        anchors.verticalCenter: parent.verticalCenter
        text: row.label
        elide: Text.ElideRight
        color: Style.prUniverseAmbiance.colorBtn
        font.family: Style.prUniverseAmbiance.font1
        font.pixelSize: Style.prUniverseAmbiance.fontSize26
    }

    // The right side of the row: a switch, a value, a button. It is as wide as
    // the system's switch, so a value lines up with the switch's own labels.
    Item {
        id: slot

        anchors.right: parent.right
        anchors.rightMargin: row.rightSlotMargin
        anchors.verticalCenter: parent.verticalCenter
        width: row.rightSlotWidth
        height: ScreenInfo.dpiPx(40)
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: ScreenInfo.dpiPx(1)
        color: Style.prUniverseAmbiance.colorLineSecondary
    }
}
