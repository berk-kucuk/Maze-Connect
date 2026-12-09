// Delegates reach ids from this file (the selected device, the file
// dialog). Binding component behaviour makes those resolve at compile time
// instead of being looked up by name at runtime.
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import MazeConnect.App

Item {
    id: root

    property string selectedDeviceId: ""
    property string selectedKdeDeviceId: ""

    readonly property bool kdeOn: Backend.kdeConnect.enabled === true
    readonly property var kdeDevices: kdeOn ? Backend.kdeConnectDevices : []

    onVisibleChanged: if (visible && kdeOn) Backend.refreshKdeConnect()

    FileDialog {
        id: fileDialog
        title: qsTr("Choose a file to send")
        onAccepted: Backend.sendFile(root.selectedDeviceId, selectedFile)
    }

    FileDialog {
        id: kdeFileDialog
        title: qsTr("Choose a file to send through KDE Connect")
        onAccepted: Backend.kdeConnectSendFile(root.selectedKdeDeviceId, selectedFile)
    }

    // A header rather than a floating button: a list showing a stale device
    // needs a rescan exactly as much as an empty one does, and this view has
    // nothing else to press.
    Item {
        id: topBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: scanButton.height

        SectionLabel {
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: list.count === 1 ? qsTr("1 device") : qsTr("%1 devices").arg(list.count)
        }

        MazeButton {
            id: scanButton
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Scan")
            onClicked: Backend.rescanDevices()
        }
    }

    ListView {
        id: list
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: topBar.bottom
        anchors.bottom: parent.bottom
        anchors.topMargin: 12
        clip: true
        spacing: 10
        model: Backend.devices
        boundsBehavior: Flickable.StopAtBounds

        // Tells you what to do next rather than only that there is nothing.
        // Not over KDE Connect's devices, which sit in the footer below.
        Column {
            anchors.centerIn: parent
            spacing: 14
            visible: list.count === 0 && root.kdeDevices.length === 0
            width: 420

            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("No devices yet")
                color: Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 19
            }

            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: qsTr("Open Maze Connect on your phone with both devices on the same network. Devices announce themselves and appear here.")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 13
                lineHeight: 1.45
            }

            Pill {
                width: parent.width
                label: qsTr("Or pair by address")
                value: Backend.listenAddress
            }

            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: qsTr("If your network blocks discovery, type that address into the phone.")
                color: Theme.faint
                font.family: Theme.fontSans
                font.pixelSize: 11
            }

            MazeButton {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Scan again")
                primary: true
                onClicked: Backend.rescanDevices()
            }
        }

        delegate: Rectangle {
            id: card

            required property string deviceId
            required property string name
            required property string deviceType
            required property bool paired
            required property bool connected
            required property string fingerprint
            required property string address
            required property var capabilities

            width: list.width
            height: card.paired ? 104 : 86
            radius: Theme.radiusPill + 2
            color: hover.hovered ? Theme.pillHover : Theme.pill
            Behavior on color { ColorAnimation { duration: 130 } }

            HoverHandler { id: hover }

            // Actions are anchored first and the identity block is sized
            // against them: previously both were free-floating and the
            // fingerprint line ran underneath the buttons on narrow windows.
            Row {
                id: actions
                anchors.right: parent.right
                anchors.rightMargin: 14
                anchors.top: parent.top
                anchors.topMargin: card.paired ? 18 : 24
                spacing: 7

                MazeButton {
                    text: qsTr("Pair")
                    glyph: "⇄"
                    primary: true
                    visible: !card.paired
                    onClicked: Backend.requestPairing(card.deviceId)
                }

                // Ring is here as well as on the dashboard: this is the page
                // people open when they are looking *for* a device.
                MazeButton {
                    text: qsTr("Ring")
                    glyph: "♪"
                    visible: card.paired && card.deviceType !== "desktop"
                    enabled: card.connected
                    onClicked: Backend.ringPhone(card.deviceId)
                }

                MazeButton {
                    text: qsTr("Send file")
                    glyph: "↥"
                    visible: card.paired
                    enabled: card.connected
                    onClicked: {
                        root.selectedDeviceId = card.deviceId
                        fileDialog.open()
                    }
                }

                MazeButton {
                    text: qsTr("Forget")
                    glyph: "✕"
                    destructive: true
                    visible: card.paired
                    onClicked: Backend.unpair(card.deviceId)
                }
            }

            // ---- Identity -----------------------------------------------
            // Name sits beside the buttons; the status and fingerprint get
            // their own full-width line below. Sharing one row with the
            // action buttons left no room for the fingerprint, which was
            // elided down to nonsense.
            Row {
                id: nameRow
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.right: actions.left
                anchors.rightMargin: 16
                anchors.top: parent.top
                anchors.topMargin: card.paired ? 22 : 26
                spacing: 11

                Rectangle {
                    width: 8
                    height: 8
                    radius: 4
                    anchors.verticalCenter: parent.verticalCenter
                    color: card.paired
                           ? (card.connected ? Theme.ok : Theme.unknown)
                           : Theme.warn
                }

                Text {
                    text: card.name
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 14
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, parent.width - 19)
                    elide: Text.ElideRight
                }
            }

            Text {
                // The fingerprint is the device's real identity, so it is
                // shown rather than hidden behind a details panel — it is
                // what a user compares if they ever need to check who they
                // are actually talking to.
                anchors.left: parent.left
                anchors.leftMargin: 35
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.top: nameRow.bottom
                anchors.topMargin: 5
                visible: card.paired
                text: (card.connected ? qsTr("Connected") : qsTr("Paired · not reachable"))
                      + "   ·   " + Backend.shortFingerprint(card.fingerprint)
                color: card.connected ? Theme.ok : Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            Text {
                anchors.left: nameRow.left
                anchors.leftMargin: 19
                anchors.right: actions.left
                anchors.rightMargin: 16
                anchors.top: nameRow.bottom
                anchors.topMargin: 5
                visible: !card.paired
                text: qsTr("Not paired") + "   ·   " + card.address
                color: Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            /*
             * The per-capability switches that used to sit here are gone.
             *
             * Pairing is the decision: a person compared six digits on two
             * screens and agreed on both. A second row of switches after that
             * added no choice — it only meant a freshly paired phone sat on
             * "asking the computer…" until somebody found them.
             *
             * The mechanism is still there (DeviceStore keeps the set, and
             * DeviceManager re-checks it when an answer is delivered), so a
             * way to revoke can be reintroduced without protocol changes. It
             * simply has no surface at the moment.
             */
        }

        // ---- KDE Connect ------------------------------------------------
        // Its devices, while the switch in Settings is on. Kept apart from
        // Maze Connect's own: different pairing, different guarantees, and
        // every action goes to kdeconnectd, whose settings decide what is
        // allowed.
        footer: Item {
            width: list.width
            height: root.kdeOn ? kdeColumn.implicitHeight + 22 : 0
            visible: root.kdeOn

            Column {
                id: kdeColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.topMargin: 22
                spacing: 10

                Item {
                    width: parent.width
                    height: kdeSettingsButton.height

                    SectionLabel {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("KDE Connect")
                    }

                    MazeButton {
                        id: kdeSettingsButton
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("KDE Connect settings")
                        onClicked: Backend.openKdeConnectSettings()
                    }
                }

                Text {
                    width: parent.width
                    visible: root.kdeDevices.length === 0
                    wrapMode: Text.WordWrap
                    text: Backend.kdeConnect.running
                          ? qsTr("No KDE Connect devices yet. Open the KDE Connect app on the phone, on the same network, and pair from there or here.")
                          : qsTr("KDE Connect is starting…")
                    color: Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                    lineHeight: 1.45
                }

                Repeater {
                    model: root.kdeDevices

                    Rectangle {
                        id: kdeCard

                        required property var modelData
                        readonly property bool paired: modelData.paired
                        readonly property bool reachable: modelData.reachable
                        readonly property bool asked: modelData.pairRequestedByPeer
                        readonly property bool waiting: modelData.pairRequested

                        width: kdeColumn.width
                        height: kdeCard.paired ? 86 + pluginFlow.height + 14 : 86
                        radius: Theme.radiusPill + 2
                        color: kdeHover.hovered ? Theme.pillHover : Theme.pill
                        Behavior on color { ColorAnimation { duration: 130 } }

                        HoverHandler { id: kdeHover }

                        Row {
                            id: kdeActions
                            anchors.right: parent.right
                            anchors.rightMargin: 14
                            anchors.top: parent.top
                            anchors.topMargin: 24
                            spacing: 7

                            MazeButton {
                                text: qsTr("Pair")
                                glyph: "⇄"
                                primary: true
                                visible: !kdeCard.paired && !kdeCard.asked && !kdeCard.waiting
                                enabled: kdeCard.reachable
                                onClicked: Backend.kdeConnectPair(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: qsTr("Accept")
                                primary: true
                                visible: kdeCard.asked
                                onClicked: Backend.kdeConnectAcceptPairing(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: kdeCard.asked ? qsTr("Decline") : qsTr("Cancel")
                                destructive: true
                                visible: kdeCard.asked || kdeCard.waiting
                                onClicked: Backend.kdeConnectRejectPairing(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: qsTr("Ping")
                                visible: kdeCard.paired && kdeCard.modelData.canPing
                                enabled: kdeCard.reachable
                                onClicked: Backend.kdeConnectPing(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: qsTr("Ring")
                                glyph: "♪"
                                visible: kdeCard.paired && kdeCard.modelData.canRing
                                enabled: kdeCard.reachable
                                onClicked: Backend.kdeConnectRing(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: qsTr("Clipboard")
                                visible: kdeCard.paired && kdeCard.modelData.canClipboard
                                enabled: kdeCard.reachable
                                onClicked: Backend.kdeConnectSendClipboard(kdeCard.modelData.deviceId)
                            }
                            MazeButton {
                                text: qsTr("Send file")
                                glyph: "↥"
                                visible: kdeCard.paired && kdeCard.modelData.canShare
                                enabled: kdeCard.reachable
                                onClicked: {
                                    root.selectedKdeDeviceId = kdeCard.modelData.deviceId
                                    kdeFileDialog.open()
                                }
                            }
                            MazeButton {
                                text: qsTr("Forget")
                                glyph: "✕"
                                destructive: true
                                visible: kdeCard.paired
                                onClicked: Backend.kdeConnectUnpair(kdeCard.modelData.deviceId)
                            }
                        }

                        Row {
                            id: kdeNameRow
                            anchors.left: parent.left
                            anchors.leftMargin: 16
                            anchors.right: kdeActions.left
                            anchors.rightMargin: 16
                            anchors.top: parent.top
                            anchors.topMargin: 24
                            spacing: 11

                            Rectangle {
                                width: 8
                                height: 8
                                radius: 4
                                anchors.verticalCenter: parent.verticalCenter
                                color: kdeCard.asked ? Theme.warn
                                     : kdeCard.paired
                                       ? (kdeCard.reachable ? Theme.ok : Theme.unknown)
                                       : Theme.warn
                            }

                            Text {
                                text: kdeCard.modelData.name
                                color: Theme.text
                                font.family: Theme.fontSans
                                font.pixelSize: 14
                                anchors.verticalCenter: parent.verticalCenter
                                width: Math.max(0, parent.width - 19)
                                elide: Text.ElideRight
                            }
                        }

                        Text {
                            anchors.left: kdeNameRow.left
                            anchors.leftMargin: 19
                            anchors.right: kdeActions.left
                            anchors.rightMargin: 16
                            anchors.top: kdeNameRow.bottom
                            anchors.topMargin: 5
                            // While pairing, the key is the whole point: it is
                            // what has to match on the other screen.
                            text: {
                                const d = kdeCard.modelData
                                if (kdeCard.asked)
                                    return qsTr("Wants to pair · check the key on the phone: %1").arg(d.verificationKey)
                                if (kdeCard.waiting)
                                    return qsTr("Waiting for the other device · key %1").arg(d.verificationKey)
                                if (!kdeCard.paired)
                                    return qsTr("Not paired · KDE Connect")
                                let line = kdeCard.reachable ? qsTr("Connected") : qsTr("Paired · not reachable")
                                if (d.battery >= 0)
                                    line += "   ·   " + d.battery + " %" + (d.charging ? " ⚡" : "")
                                return line + "   ·   " + qsTr("KDE Connect")
                            }
                            color: kdeCard.asked ? Theme.warn
                                 : kdeCard.paired && kdeCard.reachable ? Theme.ok : Theme.dim
                            font.family: Theme.fontMono
                            font.pixelSize: 10
                            elide: Text.ElideRight
                        }

                        // What the KDE Connect app may do here, one switch
                        // per plugin. KDE Connect keeps the setting; a plugin
                        // the phone does not support stays off.
                        Flow {
                            id: pluginFlow
                            visible: kdeCard.paired
                            anchors.left: parent.left
                            anchors.leftMargin: 35
                            anchors.right: parent.right
                            anchors.rightMargin: 14
                            anchors.top: parent.top
                            anchors.topMargin: 84
                            spacing: 6

                            Repeater {
                                model: kdeCard.paired ? (kdeCard.modelData.plugins || []) : []

                                MazeButton {
                                    required property var modelData
                                    readonly property var labels: ({
                                        kdeconnect_mpriscontrol: qsTr("Media"),
                                        kdeconnect_mousepad: qsTr("Mouse & keyboard"),
                                        kdeconnect_presenter: qsTr("Presenter"),
                                        kdeconnect_lockdevice: qsTr("Lock this computer"),
                                        kdeconnect_runcommand: qsTr("Run commands"),
                                        kdeconnect_notifications: qsTr("Notifications"),
                                        kdeconnect_clipboard: qsTr("Clipboard"),
                                        kdeconnect_sftp: qsTr("Browse phone"),
                                        kdeconnect_systemvolume: qsTr("Volume"),
                                        kdeconnect_share: qsTr("Files")
                                    })
                                    text: (modelData.on ? "● " : "○ ")
                                          + (labels[modelData.id] || modelData.id)
                                    primary: modelData.on === true
                                    enabled: kdeCard.reachable
                                    onClicked: Backend.kdeConnectSetPlugin(kdeCard.modelData.deviceId,
                                                                           modelData.id,
                                                                           modelData.on !== true)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
