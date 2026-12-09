pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * A phone paired through KDE Connect — the KDE Connect app on Android or an
 * iPhone — on the dashboard.
 *
 * It shows what KDE Connect's own plugins report: the battery, and the mobile
 * network when the phone sends a connectivity report. Every action goes to
 * kdeconnectd, so what works follows the plugins switched on for the device
 * (Devices page, or KDE Connect's own window).
 */
Rectangle {
    id: card

    /// One entry of Backend.kdeConnectDevices.
    property var phone: ({})

    signal sendFileRequested(string deviceId)
    signal sendTextRequested(string deviceId, string name)

    readonly property bool connected: phone.reachable === true

    width: parent ? parent.width : 0
    implicitHeight: body.height + footer.height + 1
    radius: 16
    color: Theme.pill
    border.width: 1
    border.color: drop.containsDrag ? Theme.ok : Theme.hairline
    Behavior on border.color { ColorAnimation { duration: 200 } }

    DropArea {
        id: drop
        anchors.fill: parent
        enabled: card.connected && card.phone.canShare === true
        keys: ["text/uri-list"]
        onDropped: (event) => {
            const list = []
            for (const url of event.urls)
                list.push(url.toString())
            Backend.kdeConnectSendFiles(card.phone.deviceId, list)
            event.acceptProposedAction()
        }
    }

    Text {
        anchors.centerIn: parent
        z: 2
        visible: drop.containsDrag
        text: qsTr("Drop to send to %1").arg(card.phone.name || "")
        color: Theme.ok
        font.family: Theme.fontSans
        font.pixelSize: 15
        font.weight: Font.DemiBold
    }

    Item {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: Math.max(gaugeColumn.height, details.height) + 40

        Column {
            id: gaugeColumn
            anchors.left: parent.left
            anchors.leftMargin: 22
            anchors.top: parent.top
            anchors.topMargin: 20
            width: 128
            spacing: 10

            BatteryGauge {
                anchors.horizontalCenter: parent.horizontalCenter
                width: 112
                height: 112
                level: card.phone.battery !== undefined ? card.phone.battery : -1
                charging: card.phone.charging === true
                dimmed: !card.connected
            }

            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: card.phone.battery !== undefined && card.phone.battery >= 0
                text: card.phone.charging === true ? qsTr("Charging") : qsTr("On battery")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 11
            }
        }

        Column {
            id: details
            anchors.left: gaugeColumn.right
            anchors.leftMargin: 22
            anchors.right: parent.right
            anchors.rightMargin: 22
            anchors.top: parent.top
            anchors.topMargin: 20
            spacing: 12

            Item {
                width: parent.width
                height: Math.max(nameText.height, stateChip.height)

                Text {
                    id: nameText
                    anchors.left: parent.left
                    anchors.right: stateChip.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: card.phone.name || ""
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 19
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Chip {
                    id: stateChip
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    icon: card.connected ? "link" : "offline"
                    tone: card.connected ? 1 : -1
                    text: card.connected ? qsTr("Linked") : qsTr("Not reachable")
                }
            }

            Text {
                width: parent.width
                text: card.phone.type === "tablet" ? qsTr("Tablet · through KDE Connect")
                                                   : qsTr("Phone · through KDE Connect")
                color: Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 11
                elide: Text.ElideRight
            }

            Flow {
                width: parent.width
                spacing: 7

                Repeater {
                    model: {
                        const chips = []
                        const p = card.phone
                        if (p.networkStrength !== undefined && p.networkStrength >= 0) {
                            const kind = p.networkType ? p.networkType : qsTr("Mobile")
                            chips.push({ icon: "cellular",
                                         text: qsTr("%1 · %2/4").arg(kind).arg(p.networkStrength),
                                         tone: p.networkStrength <= 1 ? 2 : 1 })
                        }
                        if (p.exportCommands === true)
                            chips.push({ icon: "commands", text: qsTr("Commands offered"), tone: -1 })
                        return chips
                    }

                    Chip {
                        required property var modelData
                        icon: modelData.icon
                        text: modelData.text
                        tone: modelData.tone
                    }
                }
            }

            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("Media, mouse and keyboard, presentations and locking this computer work from the KDE Connect app while those plugins are on. Storage, sudo approval and Guard need the Maze Connect app.")
                color: Theme.faint
                font.family: Theme.fontSans
                font.pixelSize: 11
                lineHeight: 1.35
            }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: body.bottom
        height: 1
        color: Theme.hairline
    }

    Item {
        id: footer
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: actions.height + 26

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 22
            anchors.right: actions.left
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("KDE Connect")
            color: Theme.faint
            font.family: Theme.fontMono
            font.pixelSize: 10
            elide: Text.ElideRight
        }

        Row {
            id: actions
            anchors.right: parent.right
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            spacing: 7

            MazeButton {
                text: qsTr("Ring")
                primary: true
                enabled: card.connected && card.phone.canRing === true
                onClicked: Backend.kdeConnectRing(card.phone.deviceId)
            }
            MazeButton {
                text: qsTr("Send file")
                enabled: card.connected && card.phone.canShare === true
                onClicked: card.sendFileRequested(card.phone.deviceId)
            }
            MazeButton {
                text: qsTr("Send text")
                enabled: card.connected && card.phone.canShare === true
                onClicked: card.sendTextRequested(card.phone.deviceId, card.phone.name || "")
            }
            MazeButton {
                text: qsTr("Clipboard")
                enabled: card.connected && card.phone.canClipboard === true
                onClicked: Backend.kdeConnectSendClipboard(card.phone.deviceId)
            }
            MazeButton {
                text: qsTr("Ping")
                enabled: card.connected && card.phone.canPing === true
                onClicked: Backend.kdeConnectPing(card.phone.deviceId)
            }
        }
    }
}
