// The divider the stock toolbar puts between a group and what follows it: the
// three-dot line from the theme, drawn at its natural size and centred on the
// strip.

import QtQuick 2.0

import UiKit 1.0

Image {
    id: separator

    anchors.verticalCenter: parent.verticalCenter
    width: ScreenInfo.dpiPx(3)
    height: ScreenInfo.dpiPx(34)
    source: configuration.prUniverseImagesSystemRepository
            + configuration.prUniverseAmbiance.image_repository
            + "fond_line.png"
}
