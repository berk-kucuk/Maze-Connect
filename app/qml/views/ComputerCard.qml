pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import MazeConnect.App

/**
 * Another paired computer on the dashboard: desktop ↔ laptop.
 *
 * What it shows is what that computer lets this one see — its system
 * reading, its command list, its media, its shared folder — each behind the
 * other machine's own switches. Everything drawn here came from the peer
 * and has been bounded by Backend::computers(); text is always plain.
 */
Rectangle {
    id: card

    /// One entry of Backend.computers.
    property var computer: ({})
    property real now: Date.now()

    readonly property string deviceId: computer.deviceId || ""
    readonly property bool connected: computer.connected === true
    readonly property var status: computer.status || ({})
    readonly property var metrics: status.metrics || []
    readonly property var facts: status.facts || []
    readonly property var commands: computer.commands || []
    readonly property var media: computer.media || ({})
    readonly property var players: media.players || []
    readonly property var player: players.length > 0 ? players[0] : null

    property bool browsing: false
    property string folderPath: ""
    property var folderEntries: []
    property string folderError: ""
    property bool watchingMedia: false
    property string lastResult: ""

    width: parent ? parent.width : 0
    implicitHeight: body.implicitHeight + 36
    radius: 16
    color: Theme.pill
    border.width: 1
    border.color: drop.containsDrag ? Theme.ok : Theme.hairline
    opacity: connected ? 1 : 0.6

    function humanSize(bytes) {
        if (bytes < 1024) return qsTr("%1 B").arg(bytes)
        if (bytes < 1024 * 1024) return qsTr("%1 KB").arg((bytes / 1024).toFixed(1))
        if (bytes < 1024 * 1024 * 1024) return qsTr("%1 MB").arg((bytes / (1024 * 1024)).toFixed(1))
        return qsTr("%1 GB").arg((bytes / (1024 * 1024 * 1024)).toFixed(2))
    }

    function age(ms) {
        if (!ms) return ""
        const seconds = Math.max(0, Math.round((card.now - ms) / 1000))
        if (seconds < 5) return qsTr("just now")
        if (seconds < 60) return qsTr("%1 s ago").arg(seconds)
        return qsTr("%1 min ago").arg(Math.round(seconds / 60))
    }

    function sendUrls(urls) {
        const list = []
        for (const u of urls)
            list.push(u.toString())
        Backend.sendFiles(card.deviceId, list)
    }

    function openFolder(path) {
        card.folderPath = path
        card.folderError = ""
        Backend.listRemoteFolder(card.deviceId, path)
    }

    // Media is pushed only while someone is looking at it.
    onConnectedChanged: if (!connected) watchingMedia = false
    onWatchingMediaChanged: if (connected) Backend.watchRemoteMedia(deviceId, watchingMedia)
    Component.onDestruction: if (watchingMedia) Backend.watchRemoteMedia(deviceId, false)

    Connections {
        target: Backend
        function onRemoteFolderListed(deviceId, path, entries, error) {
            if (deviceId !== card.deviceId)
                return
            card.folderPath = path
            card.folderEntries = entries
            card.folderError = error
        }
        function onRemoteCommandFinished(deviceId, commandId, exitCode, output, error) {
            if (deviceId !== card.deviceId)
                return
            card.lastResult = error !== "" ? error
                            : qsTr("%1 · exit %2").arg(commandId).arg(exitCode)
                              + (output !== "" ? "\n" + output.slice(-600) : "")
        }
    }

    FileDialog {
        id: fileDialog
        title: qsTr("Choose files to send")
        fileMode: FileDialog.OpenFiles
        onAccepted: card.sendUrls(selectedFiles)
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a folder to send")
        onAccepted: card.sendUrls([selectedFolder])
    }

    MessageDialog {
        id: confirmRun
        property string commandId: ""
        property string label: ""
        text: qsTr("Run “%1” on %2?").arg(label).arg(card.computer.name)
        buttons: MessageDialog.Ok | MessageDialog.Cancel
        onAccepted: Backend.runRemoteCommand(card.deviceId, commandId)
    }

    DropArea {
        id: drop
        anchors.fill: parent
        enabled: card.connected && card.computer.canFiles === true
        keys: ["text/uri-list"]
        onDropped: (event) => {
            card.sendUrls(event.urls)
            event.acceptProposedAction()
        }
    }

    Column {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 18
        spacing: 14

        // ---- Header ------------------------------------------------------
        Item {
            width: parent.width
            height: Math.max(title.implicitHeight, headerButtons.implicitHeight)

            Column {
                id: title
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3
                Text {
                    textFormat: Text.PlainText
                    text: card.computer.name || ""
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 17
                }
                Text {
                    textFormat: Text.PlainText
                    text: !card.connected ? qsTr("Not reachable")
                        : card.computer.error !== "" && card.computer.error !== undefined
                          ? card.computer.error
                        : card.computer.updatedMs > 0
                          ? qsTr("Linked · %1 · updated %2").arg(card.status.hostname || "")
                                                            .arg(card.age(card.computer.updatedMs))
                          : qsTr("Linked")
                    color: Theme.dim
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                }
            }

            Row {
                id: headerButtons
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                MazeButton {
                    text: qsTr("Refresh")
                    enabled: card.connected
                    onClicked: Backend.refreshComputer(card.deviceId)
                }
            }
        }

        // ---- System reading ---------------------------------------------
        Grid {
            width: parent.width
            columns: 3
            columnSpacing: 12
            rowSpacing: 10
            visible: card.metrics.length > 0
            Repeater {
                model: card.metrics.slice(0, 6)
                delegate: Meter {
                    required property var modelData
                    width: (card.width - 36 - 24) / 3
                    label: modelData.label
                    percent: modelData.percent
                    detail: modelData.detail
                }
            }
        }

        Text {
            width: parent.width
            visible: card.connected && card.computer.canStatus !== true
            wrapMode: Text.WordWrap
            text: qsTr("%1 does not share its system reading with this computer. Turn on “System status” for this computer there.").arg(card.computer.name)
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 12
        }

        Flow {
            width: parent.width
            spacing: 8
            visible: card.facts.length > 0
            Repeater {
                model: card.facts.slice(0, 8)
                delegate: Chip {
                    required property var modelData
                    text: modelData
                }
            }
        }

        // ---- Files and clipboard ----------------------------------------
        Flow {
            width: parent.width
            spacing: 8
            MazeButton {
                text: qsTr("Send files")
                glyph: "↥"
                enabled: card.connected && card.computer.canFiles === true
                onClicked: fileDialog.open()
            }
            MazeButton {
                text: qsTr("Send a folder")
                enabled: card.connected && card.computer.canFiles === true
                onClicked: folderDialog.open()
            }
            MazeButton {
                text: qsTr("Send clipboard")
                enabled: card.connected && card.computer.canClipboard === true
                onClicked: Backend.pushClipboardTo(card.deviceId)
            }
            MazeButton {
                text: card.browsing ? qsTr("Close shared folder") : qsTr("Browse its shared folder")
                enabled: card.connected && card.computer.canFolder === true
                onClicked: {
                    card.browsing = !card.browsing
                    if (card.browsing)
                        card.openFolder("")
                }
            }
            MazeButton {
                text: card.watchingMedia ? qsTr("Hide media") : qsTr("Media")
                enabled: card.connected && card.computer.canMedia === true
                onClicked: card.watchingMedia = !card.watchingMedia
            }
        }

        MazeButton {
            // Off unless the user says so, for this one computer.
            text: card.computer.autoAcceptFiles === true
                  ? qsTr("✓ Files from %1 arrive without asking").arg(card.computer.name)
                  : qsTr("Accept files from %1 without asking").arg(card.computer.name)
            primary: card.computer.autoAcceptFiles === true
            onClicked: Backend.setAutoAcceptFiles(card.deviceId, card.computer.autoAcceptFiles !== true)
        }

        Text {
            width: parent.width
            visible: card.connected && card.computer.canFiles === true
            text: qsTr("Tip: drop files or folders on this card to send them.")
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 11
        }

        // ---- Shared folder ------------------------------------------------
        Rectangle {
            width: parent.width
            visible: card.browsing
            height: visible ? folderColumn.implicitHeight + 20 : 0
            radius: 10
            color: "#0E0E12"
            border.width: 1
            border.color: Theme.hairline

            Column {
                id: folderColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 10
                spacing: 4

                Row {
                    spacing: 10
                    MazeButton {
                        text: qsTr("Up")
                        enabled: card.folderPath !== ""
                        onClicked: {
                            const i = card.folderPath.lastIndexOf("/")
                            card.openFolder(i > 0 ? card.folderPath.slice(0, i) : "")
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        textFormat: Text.PlainText
                        text: "/" + card.folderPath
                        color: Theme.dim
                        font.family: Theme.fontMono
                        font.pixelSize: 11
                    }
                }

                Text {
                    visible: card.folderError !== ""
                    textFormat: Text.PlainText
                    text: card.folderError
                    color: Theme.bad
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }

                Text {
                    visible: card.folderError === "" && card.folderEntries.length === 0
                    text: qsTr("Empty")
                    color: Theme.faint
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }

                Repeater {
                    model: card.folderEntries.slice(0, 300)
                    delegate: Rectangle {
                        id: entry
                        required property var modelData
                        width: folderColumn.width
                        height: 28
                        radius: 6
                        color: entryArea.containsMouse ? Theme.pillHover : "transparent"
                        Text {
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 140
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: (entry.modelData.dir ? "▸ " : "   ") + entry.modelData.name
                            color: Theme.text
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                        }
                        Text {
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: entry.modelData.dir ? "" : card.humanSize(entry.modelData.size) + "  ↧"
                            color: Theme.dim
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                        }
                        MouseArea {
                            id: entryArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                const path = card.folderPath === "" ? entry.modelData.name
                                                                   : card.folderPath + "/" + entry.modelData.name
                                if (entry.modelData.dir)
                                    card.openFolder(path)
                                else
                                    Backend.fetchRemoteFile(card.deviceId, path)
                            }
                        }
                    }
                }
            }
        }

        // ---- Media --------------------------------------------------------
        Rectangle {
            width: parent.width
            visible: card.watchingMedia
            height: visible ? mediaColumn.implicitHeight + 20 : 0
            radius: 10
            color: "#0E0E12"
            border.width: 1
            border.color: Theme.hairline

            Column {
                id: mediaColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 10
                spacing: 8

                // The cover the player on that computer shows.
                Image {
                    visible: card.player !== null && (card.player.artSource || "") !== ""
                    width: 160
                    height: visible ? 160 : 0
                    source: card.player ? (card.player.artSource || "") : ""
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    sourceSize.width: 320
                    sourceSize.height: 320
                }

                Text {
                    width: parent.width
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    text: card.media.error ? card.media.error
                        : card.player ? (card.player.title || card.player.name || "")
                                        + (card.player.artist ? " — " + card.player.artist : "")
                        : qsTr("Nothing is playing there.")
                    color: card.media.error ? Theme.bad : Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 13
                }

                Row {
                    spacing: 8
                    visible: card.player !== null
                    MazeButton {
                        text: "⏮"
                        enabled: card.player && card.player.canPrevious === true
                        onClicked: Backend.remoteMediaCommand(card.deviceId, card.player.id, "previous", 0)
                    }
                    MazeButton {
                        text: card.player && card.player.status === "playing" ? "⏸" : "▶"
                        primary: true
                        onClicked: Backend.remoteMediaCommand(card.deviceId, card.player.id, "playPause", 0)
                    }
                    MazeButton {
                        text: "⏭"
                        enabled: card.player && card.player.canNext === true
                        onClicked: Backend.remoteMediaCommand(card.deviceId, card.player.id, "next", 0)
                    }
                }
            }
        }

        // ---- Commands -----------------------------------------------------
        SectionLabel {
            visible: card.commands.length > 0
            size: 9
            text: qsTr("Commands on %1").arg(card.computer.name)
        }

        Flow {
            width: parent.width
            spacing: 8
            visible: card.commands.length > 0
            Repeater {
                model: card.commands
                delegate: MazeButton {
                    required property var modelData
                    readonly property bool running: (card.computer.running || []).indexOf(modelData.id) >= 0
                    text: running ? qsTr("%1 …").arg(modelData.label) : modelData.label
                    enabled: card.connected && !running
                    onClicked: {
                        if (modelData.confirm) {
                            confirmRun.commandId = modelData.id
                            confirmRun.label = modelData.label
                            confirmRun.open()
                        } else {
                            Backend.runRemoteCommand(card.deviceId, modelData.id)
                        }
                    }
                }
            }
        }

        Text {
            width: parent.width
            visible: card.connected && card.commands.length === 0 && card.computer.canCommands === true
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: card.computer.commandsError !== "" && card.computer.commandsError !== undefined
                  ? card.computer.commandsError
                  : qsTr("No commands defined on %1.").arg(card.computer.name)
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 12
        }

        Text {
            width: parent.width
            visible: card.lastResult !== ""
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 8
            elide: Text.ElideRight
            textFormat: Text.PlainText
            text: card.lastResult
            color: Theme.dim
            font.family: Theme.fontMono
            font.pixelSize: 11
        }
    }
}
