                            // >>> NWR nacwavereborn-core (entry)
                            // The tool's entry, in the slot the MirrorLink button
                            // has. MirrorLink is switched off here while this is in
                            // place, so the row keeps its four slots and the
                            // neighbouring buttons do not move. The assignment is
                            // imperative on purpose: it overrides the stock
                            // condition while this block is in the file, and taking
                            // the block out brings the stock behaviour back,
                            // untouched.
                            Loader {
                                id: nwrEntry

                                source: "nwr/NwrEntryButton.qml"

                                Component.onCompleted: internet_6101_Button_MirrorLink.visible = false
                                onLoaded: item.activated.connect(nwrPage.show)
                            }
                            // <<< NWR nacwavereborn-core (entry)
