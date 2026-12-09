// Delegates call helpers defined on this file's root.
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import MazeConnect.App

Item {
    id: root

    // Everything linked that takes files: phones and computers alike.
    readonly property var targets: {
        const out = []
        for (const p of Backend.phones)
            if (p.connected && p.canFiles === true)
                out.push({ deviceId: p.deviceId, name: p.name })
        for (const c of Backend.computers)
            if (c.connected && c.canFiles === true)
                out.push({ deviceId: c.deviceId, name: c.name })
        // Through KDE Connect: files only — it does not send folders.
        if (Backend.kdeConnect.enabled === true)
            for (const k of Backend.kdeConnectDevices)
                if (k.paired && k.reachable && k.canShare === true)
                    out.push({ deviceId: k.deviceId, name: k.name, kde: true })
        return out
    }
    property string chosenId: ""
    // The chosen device while it is still linked, else the first one.
    readonly property var target: {
        for (const t of targets)
            if (t.deviceId === chosenId)
                return t
        return targets.length > 0 ? targets[0] : null
    }

    function sendUrls(urls) {
        if (!root.target || urls.length === 0)
            return
        const list = []
        for (const u of urls)
            list.push(u.toString())
        Backend.sendFiles(root.target.deviceId, list)
    }

    FileDialog {
        id: fileDialog
        title: qsTr("Choose files to send")
        fileMode: FileDialog.OpenFiles
        onAccepted: root.sendUrls(selectedFiles)
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a folder to send")
        onAccepted: root.sendUrls([selectedFolder])
    }

    // Files and folders dropped anywhere on the page go as one batch — the
    // other side is asked once, not once per file.
    DropArea {
        id: drop
        anchors.fill: parent
        enabled: root.target !== null
        keys: ["text/uri-list"]
        onDropped: (event) => {
            root.sendUrls(event.urls)
            event.acceptProposedAction()
        }
        Rectangle {
            anchors.fill: parent
            visible: drop.containsDrag
            radius: Theme.radiusPanel
            color: Qt.rgba(1, 1, 1, 0.04)
            border.width: 2
            border.color: Theme.panelBorder
            z: 10
            Text {
                anchors.centerIn: parent
                text: root.target ? qsTr("Drop to send to %1").arg(root.target.name) : ""
                color: Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 18
            }
        }
    }

    function eta(seconds) {
        if (seconds < 0)
            return ""
        if (seconds < 60)
            return qsTr("%1 s left").arg(seconds)
        if (seconds < 3600)
            return qsTr("%1 min left").arg(Math.ceil(seconds / 60))
        return qsTr("%1 h left").arg((seconds / 3600).toFixed(1))
    }

    function humanSize(bytes) {
        if (bytes < 1024)
            return qsTr("%1 B").arg(bytes)
        if (bytes < 1024 * 1024)
            return qsTr("%1 KB").arg((bytes / 1024).toFixed(1))
        if (bytes < 1024 * 1024 * 1024)
            return qsTr("%1 MB").arg((bytes / (1024 * 1024)).toFixed(1))
        return qsTr("%1 GB").arg((bytes / (1024 * 1024 * 1024)).toFixed(2))
    }

    Item {
        id: topBar
        width: parent.width
        height: clearButton.height

        SectionLabel {
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Transfers")
        }

        Row {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 12

            // Which device "Send" goes to, when more than one is linked.
            Repeater {
                model: root.targets.length > 1 ? root.targets : []
                delegate: MazeButton {
                    required property var modelData
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData.name
                    primary: root.target && root.target.deviceId === modelData.deviceId
                    onClicked: root.chosenId = modelData.deviceId
                }
            }

            MazeButton {
                text: root.target ? qsTr("Files to %1").arg(root.target.name) : qsTr("Send files")
                glyph: "↥"
                enabled: root.target !== null
                onClicked: fileDialog.open()
            }

            MazeButton {
                text: qsTr("Folder")
                enabled: root.target !== null && root.target.kde !== true
                onClicked: folderDialog.open()
            }

            MazeButton {
                text: qsTr("Open inbox")
                onClicked: Backend.openInbox()
            }

            MazeButton {
                id: clearButton
                text: qsTr("Clear finished")
                enabled: Backend.transfers.count > Backend.transfers.activeCount
                onClicked: Backend.transfers.clearFinished()
            }
        }
    }

    ListView {
        anchors.top: topBar.bottom
        anchors.topMargin: 14
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        clip: true
        spacing: 8
        model: Backend.transfers
        boundsBehavior: Flickable.StopAtBounds

        Column {
            anchors.centerIn: parent
            spacing: 10
            width: 400
            visible: Backend.transfers.count === 0

            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("No transfers")
                color: Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 18
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: root.target
                      ? qsTr("Send files or a whole folder, or drop them here — the other side is asked once for all of them. Files you send or accept appear here while they move, and stay until you clear them.")
                      : qsTr("Link a phone or another computer to send it files. Files you send or accept appear here while they move, and stay until you clear them.")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 13
                lineHeight: 1.45
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: qsTr("Received files go to %1").arg(Backend.inboxPath)
                color: Theme.faint
                font.family: Theme.fontMono
                font.pixelSize: 10
                elide: Text.ElideMiddle
            }
        }

        delegate: Rectangle {
            id: item

            required property int transferId
            required property string deviceName
            required property string filename
            required property real received
            required property real total
            required property real progress
            required property int transferState
            required property string detail
            required property bool incoming
            required property real speed
            required property int eta

            width: ListView.view.width
            height: 74
            radius: Theme.radiusPill
            color: Theme.pill

            readonly property color stateColor:
                item.transferState === 1 ? Theme.ok
              : item.transferState === 2 ? Theme.bad
              : item.transferState === 3 ? Theme.dim
              : Theme.text
            readonly property bool active: item.transferState === 0 || item.transferState === 3

            Row {
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.top: parent.top
                anchors.topMargin: 14
                spacing: 10

                Text {
                    text: item.incoming ? "↧" : "↥"
                    color: item.stateColor
                    font.family: Theme.fontMono
                    font.pixelSize: 13
                }

                Text {
                    textFormat: Text.PlainText   // peer-supplied: never interpret markup
                    text: item.filename
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 13
                    elide: Text.ElideMiddle
                    width: Math.min(implicitWidth, item.width - 420)
                }
            }

            Row {
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.top: parent.top
                anchors.topMargin: 10
                spacing: 10

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: item.transferState === 1 ? qsTr("Done")
                        : item.transferState === 2 ? qsTr("Failed")
                        : item.transferState === 3 ? qsTr("Waiting for an answer")
                        : root.humanSize(item.received) + " / " + root.humanSize(item.total)
                          + (item.speed > 0 ? "  ·  " + root.humanSize(item.speed) + "/s" : "")
                          + (item.eta >= 0 ? "  ·  " + root.eta(item.eta) : "")
                    color: item.stateColor
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: item.transferState === 1 && item.incoming && item.detail !== ""
                    text: qsTr("Open")
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                    font.underline: openArea.containsMouse
                    MouseArea {
                        id: openArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Backend.openReceived(item.detail)
                    }
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: item.transferState === 1 && item.incoming && item.detail !== ""
                    text: qsTr("Show in folder")
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                    font.underline: showArea.containsMouse
                    MouseArea {
                        id: showArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Backend.showReceivedInFolder(item.detail)
                    }
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: item.active
                    text: "✕"
                    color: cancelArea.containsMouse ? Theme.bad : Theme.dim
                    font.family: Theme.fontMono
                    font.pixelSize: 13
                    MouseArea {
                        id: cancelArea
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Backend.cancelTransfer(item.transferId)
                    }
                }
            }

            // Progress track. Stays visible when finished so a completed row
            // still reads as a full bar rather than an empty one.
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 26
                height: 3
                radius: 1.5
                color: Qt.rgba(1, 1, 1, 0.08)

                Rectangle {
                    width: parent.width * Math.max(0, Math.min(1, item.progress))
                    height: parent.height
                    radius: parent.radius
                    color: item.stateColor
                    Behavior on width { NumberAnimation { duration: 180 } }
                }
            }

            Text {
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 9
                width: parent.width - 32
                elide: Text.ElideMiddle
                textFormat: Text.PlainText   // peer-supplied: never interpret markup
                text: item.detail !== ""
                      ? item.detail
                      : (item.incoming ? qsTr("From %1") : qsTr("To %1")).arg(item.deviceName)
                color: Theme.faint
                font.family: Theme.fontMono
                font.pixelSize: 10
            }
        }
    }
}
