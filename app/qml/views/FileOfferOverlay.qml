import QtQuick
import QtQuick.Controls
import MazeConnect.App

/**
 * Incoming files always wait for an answer, unless the user switched that
 * off for one device. Nothing is written to disk before the user accepts,
 * so a paired device cannot quietly drop files onto this machine.
 *
 * Every waiting offer is here at once — a batch as one entry, answered
 * once — so a second file never hides the first.
 */
Item {
    id: root
    anchors.fill: parent
    readonly property var groups: Backend.pendingOffers
    visible: groups.length > 0

    // Kept for Main.qml's old hook; the queue drives itself.
    function show(device, transfer, name, size) {}

    function humanSize(bytes) {
        if (bytes < 1024)
            return qsTr("%1 bytes").arg(bytes)
        if (bytes < 1024 * 1024)
            return qsTr("%1 KB").arg((bytes / 1024).toFixed(1))
        if (bytes < 1024 * 1024 * 1024)
            return qsTr("%1 MB").arg((bytes / (1024 * 1024)).toFixed(1))
        return qsTr("%1 GB").arg((bytes / (1024 * 1024 * 1024)).toFixed(2))
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        onClicked: {}
    }

    Rectangle {
        anchors.fill: parent
        color: "#000000"
        opacity: 0.86
    }

    Rectangle {
        anchors.centerIn: parent
        width: 520
        height: Math.min(parent.height - 80, column.implicitHeight + 64)
        radius: Theme.radiusPanel
        color: "#0B0B0E"
        border.width: 1
        border.color: Theme.panelBorder
        clip: true

        Column {
            id: column
            anchors.top: parent.top
            anchors.topMargin: 32
            anchors.horizontalCenter: parent.horizontalCenter
            width: parent.width - 64
            spacing: 16

            Row {
                width: parent.width
                SectionLabel {
                    width: parent.width - allButtons.width
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.groups.length === 1 ? qsTr("Incoming files")
                                                   : qsTr("Incoming files · %1 waiting").arg(root.groups.length)
                }
                Row {
                    id: allButtons
                    spacing: 8
                    visible: root.groups.length > 1
                    MazeButton {
                        text: qsTr("Decline all")
                        destructive: true
                        onClicked: Backend.respondToAllOffers(false)
                    }
                    MazeButton {
                        text: qsTr("Accept all")
                        primary: true
                        onClicked: Backend.respondToAllOffers(true)
                    }
                }
            }

            ListView {
                id: list
                width: parent.width
                height: Math.min(contentHeight, root.height - 260)
                spacing: 12
                clip: true
                model: root.groups
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                delegate: Rectangle {
                    id: card
                    required property var modelData
                    readonly property var files: modelData.files
                    readonly property bool isBatch: modelData.batchId !== ""
                    property bool expanded: false
                    width: list.width
                    height: cardColumn.implicitHeight + 28
                    radius: 10
                    color: "#121217"
                    border.width: 1
                    border.color: Theme.panelBorder

                    Column {
                        id: cardColumn
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 14
                        spacing: 8

                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            text: qsTr("From %1").arg(card.modelData.deviceName)
                            color: Theme.dim
                            font.family: Theme.fontSans
                            font.pixelSize: 12
                        }

                        Text {
                            width: parent.width
                            wrapMode: Text.WrapAnywhere
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            textFormat: Text.PlainText   // peer-supplied: never interpret markup
                            text: card.files.length === 1
                                  ? card.files[0].name
                                  : qsTr("%1 files").arg(Math.max(card.files.length, card.modelData.announcedCount))
                            color: Theme.text
                            font.family: Theme.fontMono
                            font.pixelSize: 15
                        }

                        Text {
                            text: card.isBatch && card.modelData.announcedCount > card.files.length
                                  ? qsTr("%1 · %2 of %3 announced so far")
                                        .arg(root.humanSize(card.modelData.announcedBytes))
                                        .arg(card.files.length).arg(card.modelData.announcedCount)
                                  : root.humanSize(card.modelData.totalBytes)
                            color: Theme.dim
                            font.family: Theme.fontSans
                            font.pixelSize: 13
                        }

                        Text {
                            visible: card.files.length > 1
                            text: card.expanded ? qsTr("Hide the list") : qsTr("Show the list")
                            color: Theme.text
                            font.family: Theme.fontSans
                            font.pixelSize: 12
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: card.expanded = !card.expanded
                            }
                        }

                        Column {
                            visible: card.expanded
                            width: parent.width
                            spacing: 2
                            Repeater {
                                model: card.expanded ? card.files.slice(0, 200) : []
                                delegate: Text {
                                    required property var modelData
                                    width: parent.width
                                    elide: Text.ElideMiddle
                                    textFormat: Text.PlainText
                                    text: modelData.name + "  ·  " + root.humanSize(modelData.size)
                                    color: Theme.dim
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11
                                }
                            }
                        }

                        Row {
                            anchors.right: parent.right
                            spacing: 10

                            MazeButton {
                                text: qsTr("Decline")
                                glyph: "✕"
                                destructive: true
                                onClicked: Backend.respondToOfferGroup(card.modelData.deviceId,
                                                                       card.modelData.batchId,
                                                                       card.modelData.transferId, false)
                            }

                            MazeButton {
                                text: card.files.length > 1 || card.isBatch ? qsTr("Accept all") : qsTr("Accept")
                                glyph: "✓"
                                primary: true
                                onClicked: Backend.respondToOfferGroup(card.modelData.deviceId,
                                                                       card.modelData.batchId,
                                                                       card.modelData.transferId, true)
                            }
                        }
                    }
                }
            }

            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("Saves to %1. To skip this question for your own computers, switch on “Accept files without asking” on the device.").arg(Backend.inboxPath)
                color: Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 11
            }
        }
    }
}
