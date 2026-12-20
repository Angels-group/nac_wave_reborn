// The entry that opens the tool's page, placed in the Connected Apps screen
// where the MirrorLink entry used to be. It is built like the entries next to
// it -- the same button, the same icon size, the same label -- so the row looks
// untouched.
//
// The icon comes from the theme as well, so it carries the same three states
// the neighbouring entries have: the plain one, the pressed one and the
// disabled one, which the theme resolves from the base name by its own suffix
// rules.

import QtQuick 2.0

import UiKit 1.0

PanelButton {
    id: entry

    iconSource: "image://ambiance/PP_secondary/nwr"
    text: "NacWave Reborn"

    // Raised when the entry is pressed. Whoever placed the entry decides what
    // opens; the page of this feature is NwrSettingsPage.
    signal activated()

    onClicked: entry.activated()
}
