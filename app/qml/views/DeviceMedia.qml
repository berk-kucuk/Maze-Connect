pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * What is playing on another computer, and the keys to control it.
 *
 * The other computer pushes its players only while someone watches, so the
 * watch is held exactly while this tab is on screen.
 */
Item {
    id: root

    property var view: null

    readonly property string deviceId: view ? view.deviceId : ""
    readonly property var media: view ? (view.record.media || ({})) : ({})
    readonly property var players: media.players || []
    property int chosen: 0
    readonly property var player: players.length > 0 ? players[Math.min(chosen, players.length - 1)] : null

    readonly property bool watching: visible && view !== null && view.onScreen && view.connected
    property string watchedId: ""
    onWatchingChanged: sync()
    onDeviceIdChanged: { chosen = 0; sync() }
    Component.onDestruction: if (watchedId !== "") Backend.watchRemoteMedia(watchedId, false)

    function sync() {
        const want = watching ? deviceId : ""
        if (want === watchedId)
            return
        if (watchedId !== "")
            Backend.watchRemoteMedia(watchedId, false)
        watchedId = want
        if (want !== "")
            Backend.watchRemoteMedia(want, true)
    }

    function command(action) {
        if (player)
            Backend.remoteMediaCommand(deviceId, player.id, action, 0)
    }

    Rectangle {
        id: card
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 236
        radius: 18
        color: Theme.pill
        border.width: 1
        border.color: Theme.hairline

        // The cover the player there shows, or a well with a note in it.
        Rectangle {
            id: art
            anchors.left: parent.left
            anchors.leftMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            width: 196
            height: 196
            radius: 12
            color: "#0E0E12"
            border.width: 1
            border.color: Theme.hairline
            clip: true

            MazeIcon {
                anchors.centerIn: parent
                width: 48
                height: 48
                name: "music"
                color: Theme.faint
                visible: cover.status !== Image.Ready
            }
            Image {
                id: cover
                anchors.fill: parent
                source: root.player ? (root.player.artSource || "") : ""
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                sourceSize.width: 400
                sourceSize.height: 400
            }
        }

        Column {
            anchors.left: art.right
            anchors.leftMargin: 26
            anchors.right: parent.right
            anchors.rightMargin: 22
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            SectionLabel {
                size: 9
                text: root.player ? (root.player.name || qsTr("Media"))
                                  : qsTr("Media")
            }

            Text {
                width: parent.width
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: root.media.error ? root.media.error
                    : root.player ? (root.player.title || root.player.name || "")
                    : root.view && !root.view.connected ? qsTr("Not reachable")
                    : qsTr("Nothing is playing there.")
                color: root.media.error ? Theme.bad : Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 22
                font.weight: Font.DemiBold
            }

            Text {
                width: parent.width
                visible: text !== ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: root.player ? (root.player.artist || "") : ""
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 14
            }

            Item { width: 1; height: 10 }

            Row {
                spacing: 10
                visible: root.player !== null

                ActionTile {
                    width: 70
                    height: 54
                    icon: "back"
                    label: ""
                    enabled: root.player !== null && root.player.canPrevious === true
                    onClicked: root.command("previous")
                }
                ActionTile {
                    width: 90
                    height: 54
                    icon: "play"
                    label: root.player && root.player.status === "playing" ? qsTr("Pause") : qsTr("Play")
                    active: root.player !== null && root.player.status === "playing"
                    onClicked: root.command("playPause")
                }
                ActionTile {
                    width: 70
                    height: 54
                    icon: "chevron"
                    label: ""
                    enabled: root.player !== null && root.player.canNext === true
                    onClicked: root.command("next")
                }
            }
        }
    }

    // More than one player there: pick which one the keys drive.
    Flow {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: card.bottom
        anchors.topMargin: 14
        spacing: 8
        visible: root.players.length > 1

        Repeater {
            model: root.players
            MazeButton {
                required property var modelData
                required property int index
                text: modelData.name || modelData.id
                primary: index === Math.min(root.chosen, root.players.length - 1)
                onClicked: root.chosen = index
            }
        }
    }
}
