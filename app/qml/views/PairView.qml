pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * Pairing a new device.
 *
 * Devices on the network that are not paired yet, Maze Connect's and — while
 * the switch is on — KDE Connect's, each with a Pair button; and the address
 * to type into the phone when the network blocks discovery. Paired devices
 * are not listed here: they are in the sidebar, each with its own page.
 */
Flickable {
    id: root

    signal openDevice(string deviceId)

    readonly property bool kdeOn: Backend.kdeConnect.enabled === true
    readonly property var kdeNearby: {
        if (!kdeOn)
            return []
        const out = []
        for (const d of Backend.kdeConnectDevices)
            if (d.paired !== true)
                out.push(d)
        return out
    }
    readonly property int mazeNearby: Math.max(0, Backend.devices.count - Backend.pairedCount)
    readonly property int nearby: mazeNearby + kdeNearby.length

    onVisibleChanged: if (visible && kdeOn) Backend.refreshKdeConnect()

    contentHeight: column.implicitHeight + 10
    clip: true
    boundsBehavior: Flickable.StopAtBounds

    Column {
        id: column
        width: root.width
        spacing: 14

        // ---- How -------------------------------------------------------
        Rectangle {
            width: parent.width
            height: howRow.implicitHeight + 40
            radius: 18
            color: Theme.pill
            border.width: 1
            border.color: Theme.hairline

            Row {
                id: howRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 24
                anchors.rightMargin: 24
                spacing: 22

                Rectangle {
                    width: 64
                    height: 64
                    radius: 32
                    anchors.verticalCenter: parent.verticalCenter
                    color: "transparent"
                    border.width: 1
                    border.color: Theme.panelBorder

                    MazeIcon {
                        anchors.centerIn: parent
                        width: 28
                        height: 28
                        name: "scan"
                        color: Theme.text

                        SequentialAnimation on opacity {
                            running: root.visible
                            loops: Animation.Infinite
                            NumberAnimation { to: 0.35; duration: 900; easing.type: Easing.InOutSine }
                            NumberAnimation { to: 1.0; duration: 900; easing.type: Easing.InOutSine }
                        }
                    }
                }

                Column {
                    width: parent.width - 64 - 22 - scanButton.width - 22
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 6

                    Text {
                        width: parent.width
                        text: root.nearby > 0 ? qsTr("Pick the device to pair")
                                              : qsTr("Looking for devices…")
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                    }
                    Text {
                        width: parent.width
                        wrapMode: Text.WordWrap
                        text: qsTr("Open Maze Connect on your phone with both devices on the same network. Devices announce themselves and appear here.")
                        color: Theme.dim
                        font.family: Theme.fontSans
                        font.pixelSize: 12
                        lineHeight: 1.4
                    }
                }

                MazeButton {
                    id: scanButton
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Scan again")
                    onClicked: Backend.rescanDevices()
                }
            }
        }

        // ---- Maze Connect devices nearby ----------------------------------
        SectionLabel {
            visible: root.mazeNearby > 0
            topPadding: 6
            text: qsTr("Nearby")
        }

        Column {
            width: parent.width
            spacing: 8

            Repeater {
                model: Backend.devices

                delegate: Rectangle {
                    id: card

                    required property string deviceId
                    required property string name
                    required property string deviceType
                    required property bool paired
                    required property string address

                    visible: !card.paired
                    width: parent ? parent.width : 0
                    height: 68
                    radius: 14
                    color: hover.hovered ? Theme.pillHover : Theme.pill
                    border.width: 1
                    border.color: Theme.hairline
                    Behavior on color { ColorAnimation { duration: 120 } }
                    HoverHandler { id: hover }

                    MazeIcon {
                        id: kindIcon
                        anchors.left: parent.left
                        anchors.leftMargin: 20
                        anchors.verticalCenter: parent.verticalCenter
                        width: 22
                        height: 22
                        name: card.deviceType === "desktop" || card.deviceType === "laptop" ? "computer" : "phone"
                        color: Theme.text
                    }

                    Column {
                        anchors.left: kindIcon.right
                        anchors.leftMargin: 16
                        anchors.right: pairButton.left
                        anchors.rightMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            text: card.name
                            color: Theme.text
                            font.family: Theme.fontSans
                            font.pixelSize: 14
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            text: qsTr("Maze Connect") + "   ·   " + card.address
                            color: Theme.dim
                            font.family: Theme.fontMono
                            font.pixelSize: 10
                            elide: Text.ElideRight
                        }
                    }

                    MazeButton {
                        id: pairButton
                        anchors.right: parent.right
                        anchors.rightMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Pair")
                        glyph: "⇄"
                        primary: true
                        onClicked: Backend.requestPairing(card.deviceId)
                    }
                }
            }
        }

        // ---- KDE Connect devices nearby -----------------------------------
        Item {
            width: parent.width
            height: kdeSettings.height
            visible: root.kdeOn

            SectionLabel {
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("KDE Connect")
            }
            MazeButton {
                id: kdeSettings
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("KDE Connect settings")
                onClicked: Backend.openKdeConnectSettings()
            }
        }

        Text {
            width: parent.width
            visible: root.kdeOn && root.kdeNearby.length === 0
            wrapMode: Text.WordWrap
            text: Backend.kdeConnect.running
                  ? qsTr("No KDE Connect devices yet. Open the KDE Connect app on the phone, on the same network, and pair from there or here.")
                  : qsTr("KDE Connect is starting…")
            color: Theme.dim
            font.family: Theme.fontSans
            font.pixelSize: 12
            lineHeight: 1.4
        }

        Repeater {
            model: root.kdeNearby

            Rectangle {
                id: kdeCard
                required property var modelData
                readonly property bool asked: modelData.pairRequestedByPeer === true
                readonly property bool waiting: modelData.pairRequested === true

                width: column.width
                height: 68
                radius: 14
                color: Theme.pill
                border.width: 1
                border.color: asked ? Theme.warn : Theme.hairline

                MazeIcon {
                    id: kdeIcon
                    anchors.left: parent.left
                    anchors.leftMargin: 20
                    anchors.verticalCenter: parent.verticalCenter
                    width: 22
                    height: 22
                    name: kdeCard.modelData.type === "desktop" || kdeCard.modelData.type === "laptop" ? "computer" : "phone"
                    color: Theme.text
                }

                Column {
                    anchors.left: kdeIcon.right
                    anchors.leftMargin: 16
                    anchors.right: kdeButtons.left
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    Text {
                        width: parent.width
                        textFormat: Text.PlainText
                        text: kdeCard.modelData.name
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 14
                        elide: Text.ElideRight
                    }
                    Text {
                        width: parent.width
                        // While pairing, the key is the whole point: it is
                        // what has to match on the other screen.
                        text: kdeCard.asked
                              ? qsTr("Wants to pair · check the key on the phone: %1").arg(kdeCard.modelData.verificationKey)
                              : kdeCard.waiting
                                ? qsTr("Waiting for the other device · key %1").arg(kdeCard.modelData.verificationKey)
                                : qsTr("Not paired · KDE Connect")
                        color: kdeCard.asked ? Theme.warn : Theme.dim
                        font.family: Theme.fontMono
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }

                Row {
                    id: kdeButtons
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8

                    MazeButton {
                        text: qsTr("Pair")
                        glyph: "⇄"
                        primary: true
                        visible: !kdeCard.asked && !kdeCard.waiting
                        enabled: kdeCard.modelData.reachable === true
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
                }
            }
        }

        // ---- By address ----------------------------------------------------
        SectionLabel { topPadding: 6; text: qsTr("Or pair by address") }

        Pill {
            width: parent.width
            label: qsTr("This computer")
            value: Backend.listenAddress !== "" ? Backend.listenAddress : "—"
            trailing: MazeButton {
                text: qsTr("Copy")
                enabled: Backend.listenAddress !== ""
                onClicked: Backend.copyText(Backend.listenAddress)
            }
        }

        Text {
            width: parent.width
            wrapMode: Text.WordWrap
            text: qsTr("If your network blocks discovery, type that address into the phone.")
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 11
        }
    }
}
