// The information mark the version row carries on the right: the same "i in a
// circle" the system's own settings rows use (the Drive app's list puts it at
// the end of a row and opens a description with it), so it reads as part of the
// system rather than as an add-on.
//
// It raises clicked(); the page decides what opens. The mark comes from the
// theme, in the same three states every other pictogram has.

import QtQuick 2.0

import UiKit 1.0

Item {
    id: control

    signal clicked()

    implicitWidth: ScreenInfo.dpiPx(130)
    implicitHeight: ScreenInfo.dpiPx(40)
    width: implicitWidth
    height: implicitHeight

    // The same dotted separator the stock row puts between its switch and its
    // information mark.
    VerticalSeparator {
        id: separator

        anchors.right: infoButton.left
    }

    IconButton {
        id: infoButton

        anchors.right: parent.right
        width: ScreenInfo.dpiPx(80)
        height: parent.height
        iconSource: "0079_N73Information_Little"
        onClicked: control.clicked()
    }
}
