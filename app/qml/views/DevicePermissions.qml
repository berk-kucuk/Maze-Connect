pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import MazeConnect.App

/**
 * What this device may do here, and the way to forget it.
 *
 * These used to be rows in Settings, one list of phones per permission; a
 * person thinking "what can my phone do on this computer?" had to read
 * every list. They belong with the device.
 */
Flickable {
    id: root

    property var view: null

    readonly property string deviceId: view ? view.deviceId : ""
    readonly property var d: view ? view.record : ({})
    readonly property bool isPhone: view !== null && view.isPhone
    readonly property bool isComputer: view !== null && view.isComputer
    readonly property bool isKde: view !== null && view.isKde

    contentHeight: column.implicitHeight + 10
    clip: true
    boundsBehavior: Flickable.StopAtBounds

    MessageDialog {
        id: confirmForget
        text: qsTr("Forget %1?").arg(root.view ? root.view.name : "")
        informativeText: qsTr("It is unpaired and can no longer reach this computer. Pairing again takes the six-digit check on both screens.")
        buttons: MessageDialog.Ok | MessageDialog.Cancel
        onAccepted: root.isKde ? Backend.kdeConnectUnpair(root.deviceId) : Backend.unpair(root.deviceId)
    }

    readonly property var kdeLabels: ({
        kdeconnect_mpriscontrol: [qsTr("Media"), "music"],
        kdeconnect_mousepad: [qsTr("Mouse & keyboard"), "mouse"],
        kdeconnect_presenter: [qsTr("Presenter"), "play"],
        kdeconnect_lockdevice: [qsTr("Lock this computer"), "lock"],
        kdeconnect_runcommand: [qsTr("Run commands"), "terminal"],
        kdeconnect_notifications: [qsTr("Notifications"), "bell"],
        kdeconnect_clipboard: [qsTr("Clipboard"), "clipboard"],
        kdeconnect_sftp: [qsTr("Browse phone"), "folder"],
        kdeconnect_systemvolume: [qsTr("Volume"), "music"],
        kdeconnect_share: [qsTr("Files"), "upload"]
    })

    Column {
        id: column
        width: root.width
        spacing: 10

        // ---- Maze Connect phone --------------------------------------------
        SettingRow {
            visible: root.isPhone
            icon: "mouse"
            title: qsTr("Mouse and keyboard")
            description: qsTr("Lets it move the pointer and type — anything a keyboard can do, including opening a terminal. The first time, the desktop asks you to confirm on this screen, and a banner with a Stop button stays up while it is in control. Presenting (slide keys only) needs no permission.")
            control: Toggle {
                checked: root.d.controlAllowed === true
                onToggled: Backend.setRemoteControlAllowed(root.deviceId, !checked)
            }
        }

        SettingRow {
            id: approvalRow
            visible: root.isPhone
            readonly property bool hasKey: (root.d.approvalKeyCode || "") !== ""
            icon: "key"
            title: qsTr("Unlock and approve with its fingerprint")
            description: hasKey
                ? qsTr("Unlocks this screen with your fingerprint on the phone, every time. Check that this key code matches the one on the phone before allowing it. If the phone ever sends a different key, this switches off until you allow it again.")
                : qsTr("Set it up on the phone first (Settings › Approvals); its key code then appears here to compare before you allow it.")
            control: Toggle {
                enabled: approvalRow.hasKey
                checked: root.d.approvalAllowed === true
                onToggled: Backend.setApprovalAllowed(root.deviceId, !checked)
            }
            extra: Text {
                visible: (root.d.approvalKeyCode || "") !== ""
                text: qsTr("Key  %1").arg(root.d.approvalKeyCode || "")
                color: Theme.text
                font.family: Theme.fontMono
                font.pixelSize: 13
            }
        }

        SettingRow {
            id: lockRow
            visible: root.isPhone
            readonly property bool on: Backend.proximityLockDevice === root.deviceId
            icon: "lock"
            title: qsTr("Lock this computer when it leaves")
            description: qsTr("Locks the screen when this phone drops off the network and does not come back within the delay. Coming back never unlocks anything. If this computer's own network drops, it locks too.")
            control: Toggle {
                checked: lockRow.on
                onToggled: Backend.proximityLockDevice = checked ? "" : root.deviceId
            }
            extra: Row {
                visible: Backend.proximityLockDevice === root.deviceId
                spacing: 8
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("After")
                    color: Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }
                Repeater {
                    model: [15, 30, 60, 300]
                    MazeButton {
                        required property int modelData
                        text: modelData < 60 ? qsTr("%1 s").arg(modelData) : qsTr("%1 min").arg(modelData / 60)
                        primary: Backend.proximityLockDelay === modelData
                        onClicked: Backend.proximityLockDelay = modelData
                    }
                }
            }
        }

        // ---- Maze Connect, phone or computer -------------------------------
        SettingRow {
            visible: root.isPhone || root.isComputer
            icon: "inbox"
            title: qsTr("Accept files without asking")
            description: qsTr("Files it sends go straight to your inbox instead of asking each time.")
            control: Toggle {
                checked: root.d.autoAcceptFiles === true
                onToggled: Backend.setAutoAcceptFiles(root.deviceId, !checked)
            }
        }

        Text {
            width: parent.width
            visible: root.isComputer
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: qsTr("What %1 shows this computer — its system, commands, media and shared folder — is switched on %1 itself.").arg(root.view ? root.view.name : "")
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 12
            lineHeight: 1.4
            topPadding: 4
            bottomPadding: 4
        }

        // ---- KDE Connect ---------------------------------------------------
        Text {
            width: parent.width
            visible: root.isKde
            wrapMode: Text.WordWrap
            text: qsTr("KDE Connect keeps its own pairing and permissions; Maze Connect's six-digit check, command allow-list and approvals do not apply to it. These switches are KDE Connect's plugins for this device.")
            color: Theme.dim
            font.family: Theme.fontSans
            font.pixelSize: 12
            lineHeight: 1.4
            bottomPadding: 4
        }

        Grid {
            id: pluginGrid
            width: parent.width
            visible: root.isKde
            columns: 2
            columnSpacing: 10
            rowSpacing: 10

            Repeater {
                model: root.isKde ? (root.d.plugins || []) : []

                Rectangle {
                    id: plugin
                    required property var modelData
                    readonly property var info: root.kdeLabels[modelData.id] || [modelData.id, "settings"]
                    width: (pluginGrid.width - pluginGrid.columnSpacing) / 2
                    height: 52
                    radius: 12
                    color: Theme.pill
                    border.width: 1
                    border.color: Theme.hairline

                    MazeIcon {
                        id: pluginIcon
                        anchors.left: parent.left
                        anchors.leftMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        width: 16
                        height: 16
                        name: plugin.info[1]
                        color: Theme.dim
                    }
                    Text {
                        anchors.left: pluginIcon.right
                        anchors.leftMargin: 12
                        anchors.right: pluginToggle.left
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        text: plugin.info[0]
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    Toggle {
                        id: pluginToggle
                        anchors.right: parent.right
                        anchors.rightMargin: 14
                        anchors.verticalCenter: parent.verticalCenter
                        enabled: root.view !== null && root.view.connected
                        checked: plugin.modelData.on === true
                        onToggled: Backend.kdeConnectSetPlugin(root.deviceId, plugin.modelData.id, !checked)
                    }
                }
            }
        }

        SettingRow {
            visible: root.isKde
            icon: "terminal"
            title: qsTr("Offer this computer's commands")
            description: qsTr("Lists the commands from Settings › Commands in the KDE Connect app's Run command list. It runs an entry as soon as it is tapped and the phone is sent the command lines, so entries that ask for confirmation are left out.")
            control: Toggle {
                checked: root.d.exportCommands === true
                onToggled: Backend.kdeConnectSetExportCommands(root.deviceId, !checked)
            }
        }

        // ---- Identity and forgetting -----------------------------------------
        Item { width: 1; height: 8 }

        SectionLabel { text: qsTr("This pairing") }

        Rectangle {
            width: parent.width
            height: 74
            radius: 14
            color: "transparent"
            border.width: 1
            border.color: Qt.rgba(0.88, 0.40, 0.40, 0.35)

            Column {
                anchors.left: parent.left
                anchors.leftMargin: 18
                anchors.right: forgetButton.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                spacing: 5

                Text {
                    width: parent.width
                    text: root.isKde ? qsTr("Paired through KDE Connect")
                                     : qsTr("Fingerprint")
                    color: Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 11
                }
                Text {
                    width: parent.width
                    text: root.isKde ? (root.d.verificationKey || root.deviceId)
                                     : Backend.fingerprintOf(root.deviceId)
                    color: Theme.text
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
            }

            MazeButton {
                id: forgetButton
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Forget this device")
                destructive: true
                onClicked: confirmForget.open()
            }
        }
    }
}
