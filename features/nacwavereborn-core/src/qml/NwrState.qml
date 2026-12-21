// The state the tool's own features are switched with, as the screens see it,
// and the one place the write is asked for.
//
// The state is two plain text files per feature, one line each:
//
//     <key>=1        the feature is on          <key>=0   the feature is off
//
//   /var/volatile/nwr/<key>            the session state (memory only)
//   /opt/nac_wave/config/<key>         the configured default
//
// The key is the feature's own -- "statusbar" for the CarPlay status bar,
// "startstop" for Auto disable Start-Stop and "warmup" for Comfort warm-up.
// The session state wins, the
// configured default is what the installer leaves behind, and neither file
// present means off. Nothing is ever written to the car's own storage at
// runtime: the session state lives in memory, so a reboot returns every
// feature to its configured default.
//
// Reading a file from QML works (XMLHttpRequest on a file URL), writing one
// does not. The write therefore goes through the tool's own core service, the
// same way the system's own screens reach the climate service; each feature
// brings its own action with it, so a feature that is not installed has no
// entry here at all.

import QtQuick 2.0

import GenericServiceClientPlugin 1.0

Item {
    id: state

    visible: false
    width: 0
    height: 0

    readonly property string sessionStateDir: "/var/volatile/nwr"
    readonly property string defaultStateDir: "/opt/nac_wave/config"
    readonly property string serviceName: "NacWaveRebornService"
    readonly property string serviceInterface: "continental.services.INacWaveRebornService"

    property bool serviceAvailable: false

    function statePath(directory, key) {
        return directory + "/" + key
    }

    // The state of one feature for the current session, defaulting to the
    // configured one.
    function enabled(key) {
        var session = readKey(statePath(sessionStateDir, key), key)
        if (session !== undefined) {
            return session
        }
        var configured = readKey(statePath(defaultStateDir, key), key)
        return configured === undefined ? false : configured
    }

    // Asks the core service to change it. Returns false when the service is not
    // there, which is the case until the tool's installation provides it; the
    // caller then says so instead of pretending the switch worked.
    //
    // Each feature brings its own action to the service; the pages never call
    // one that is not there.
    function setEnabled(key, value) {
        if (!serviceAvailable) {
            console.log("nacwavereborn: core service not available, " + key + " not written")
            return false
        }
        if (key === "statusbar") {
            service.sltSetStatusBarEnabled(value ? 1 : 0)
            return true
        }
        if (key === "startstop") {
            service.sltSetStartStopDisableEnabled(value ? 1 : 0)
            return true
        }
        if (key === "warmup") {
            service.sltSetComfortWarmupEnabled(value ? 1 : 0)
            return true
        }
        console.log("nacwavereborn: no action for " + key)
        return false
    }

    // Reads "<key>=1" / "<key>=0" out of a state file, or undefined when the
    // file is not there or does not say anything about the key.
    function readKey(path, key) {
        var text = readFile(path)
        if (text === undefined) {
            return undefined
        }
        var lines = text.split("\n")
        for (var i = 0; i < lines.length; ++i) {
            var line = lines[i].replace(/^\s+|\s+$/g, "")
            if (line === key + "=1") {
                return true
            }
            if (line === key + "=0") {
                return false
            }
        }
        return undefined
    }

    function readFile(path) {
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
        return request.responseText || ""
    }

    QMLGenericServiceClient {
        id: coreService

        Component.onCompleted: connectToService(state.serviceName,
                                                state.serviceInterface,
                                                1, 1, true)

        onSgnServiceAvailabilityChanged: state.serviceAvailable = isServiceAvailable
    }
}
