pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * Files with one device: sending them, what is moving now and what has
 * moved, and — for another computer — browsing the folder it shares.
 *
 * Transfers are the same list the old Transfers page drew, narrowed to this
 * device. Received files still land in the one inbox.
 */
Flickable {
    id: root

    property var view: null

    readonly property string deviceId: view ? view.deviceId : ""
    readonly property bool canBrowse: view !== null && view.isComputer && view.connected
                                      && view.record.canFolder === true

    // The shared folder, while it is open.
    property bool browsing: false
    property string folderPath: ""
    property var folderEntries: []
    property string folderError: ""

    onDeviceIdChanged: {
        browsing = false
        folderPath = ""
        folderEntries = []
        folderError = ""
    }

    function browse() {
        if (!canBrowse)
            return
        browsing = true
        openFolder("")
    }

    function openFolder(path) {
        folderPath = path
        folderError = ""
        Backend.listRemoteFolder(deviceId, path)
    }

    Connections {
        target: Backend
        function onRemoteFolderListed(deviceId, path, entries, error) {
            if (deviceId !== root.deviceId)
                return
            root.folderPath = path
            root.folderEntries = entries
            root.folderError = error
        }
    }

    function eta(seconds) {
        if (seconds < 0) return ""
        if (seconds < 60) return qsTr("%1 s left").arg(seconds)
        if (seconds < 3600) return qsTr("%1 min left").arg(Math.ceil(seconds / 60))
        return qsTr("%1 h left").arg((seconds / 3600).toFixed(1))
    }

    function humanSize(bytes) {
        if (bytes < 1024) return qsTr("%1 B").arg(bytes)
        if (bytes < 1024 * 1024) return qsTr("%1 KB").arg((bytes / 1024).toFixed(1))
        if (bytes < 1024 * 1024 * 1024) return qsTr("%1 MB").arg((bytes / (1024 * 1024)).toFixed(1))
        return qsTr("%1 GB").arg((bytes / (1024 * 1024 * 1024)).toFixed(2))
    }

    contentHeight: column.implicitHeight + 10
    clip: true
    boundsBehavior: Flickable.StopAtBounds

    Column {
        id: column
        width: root.width
        spacing: 14

        // ---- Send -------------------------------------------------------
        Rectangle {
            width: parent.width
            height: 112
            radius: 16
            color: Qt.rgba(1, 1, 1, 0.025)
            border.width: 1
            border.color: Theme.panelBorder
            opacity: root.view && root.view.canFiles ? 1 : 0.5

            MazeIcon {
                id: dropIcon
                anchors.left: parent.left
                anchors.leftMargin: 26
                anchors.verticalCenter: parent.verticalCenter
                width: 30
                height: 30
                name: "upload"
                color: Theme.dim
            }

            Column {
                anchors.left: dropIcon.right
                anchors.leftMargin: 20
                anchors.right: sendButtons.left
                anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                spacing: 5

                Text {
                    width: parent.width
                    textFormat: Text.PlainText
                    text: qsTr("Drop files here to send them to %1").arg(root.view ? root.view.name : "")
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    wrapMode: Text.WordWrap
                    text: root.view && !root.view.connected
                          ? qsTr("Not reachable. It has to be linked to take files.")
                          : root.view && root.view.isKde
                            ? qsTr("Anywhere on this page works. It is asked once for all of them; KDE Connect takes files, not folders.")
                            : qsTr("Anywhere on this page works, folders too. It is asked once for all of them.")
                    color: Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                    lineHeight: 1.35
                }
            }

            Row {
                id: sendButtons
                anchors.right: parent.right
                anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8

                MazeButton {
                    text: qsTr("Choose files")
                    primary: true
                    enabled: root.view !== null && root.view.canFiles
                    onClicked: root.view.pickFiles(root.deviceId)
                }
                MazeButton {
                    visible: root.view !== null && !root.view.isKde
                    text: qsTr("Folder")
                    enabled: root.view !== null && root.view.canFolder
                    onClicked: root.view.pickFolder(root.deviceId)
                }
            }
        }

        // ---- Its shared folder (another computer) ------------------------
        Rectangle {
            width: parent.width
            visible: root.view !== null && root.view.isComputer
            height: folderColumn.implicitHeight + 32
            radius: 16
            color: Theme.pill
            border.width: 1
            border.color: Theme.hairline

            Column {
                id: folderColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 16
                spacing: 8

                Item {
                    width: parent.width
                    height: browseButton.height

                    Row {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 10
                        MazeIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            width: 18
                            height: 18
                            name: "inbox"
                            color: Theme.dim
                        }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            textFormat: Text.PlainText
                            text: root.browsing ? "/" + root.folderPath
                                                : qsTr("Its shared folder")
                            color: Theme.text
                            font.family: root.browsing ? Theme.fontMono : Theme.fontSans
                            font.pixelSize: root.browsing ? 12 : 14
                            font.weight: root.browsing ? Font.Normal : Font.DemiBold
                        }
                    }

                    Row {
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 8
                        MazeButton {
                            visible: root.browsing
                            text: qsTr("Up")
                            enabled: root.folderPath !== ""
                            onClicked: {
                                const i = root.folderPath.lastIndexOf("/")
                                root.openFolder(i > 0 ? root.folderPath.slice(0, i) : "")
                            }
                        }
                        MazeButton {
                            id: browseButton
                            text: root.browsing ? qsTr("Close") : qsTr("Browse")
                            enabled: root.browsing || root.canBrowse
                            onClicked: root.browsing ? root.browsing = false : root.browse()
                        }
                    }
                }

                Text {
                    width: parent.width
                    visible: !root.browsing
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                    text: root.view && root.view.connected && root.view.record.canFolder !== true
                          ? qsTr("%1 does not share a folder with this computer.").arg(root.view.name)
                          : qsTr("Look through the folder %1 shares, and fetch what you need from it.").arg(root.view ? root.view.name : "")
                    color: Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }

                Text {
                    visible: root.browsing && root.folderError !== ""
                    textFormat: Text.PlainText
                    text: root.folderError
                    color: Theme.bad
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }

                Text {
                    visible: root.browsing && root.folderError === "" && root.folderEntries.length === 0
                    text: qsTr("Empty")
                    color: Theme.faint
                    font.family: Theme.fontSans
                    font.pixelSize: 12
                }

                Repeater {
                    model: root.browsing ? root.folderEntries.slice(0, 300) : []
                    delegate: Rectangle {
                        id: entry
                        required property var modelData
                        width: folderColumn.width
                        height: 32
                        radius: 8
                        color: entryHover.hovered ? Theme.pillHover : "transparent"

                        MazeIcon {
                            id: entryIcon
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            width: 15
                            height: 15
                            name: entry.modelData.dir ? "folder" : "file"
                            color: entry.modelData.dir ? Theme.text : Theme.faint
                        }
                        Text {
                            anchors.left: entryIcon.right
                            anchors.leftMargin: 10
                            anchors.right: sizeText.left
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: entry.modelData.name
                            color: Theme.text
                            font.family: Theme.fontSans
                            font.pixelSize: 13
                        }
                        Text {
                            id: sizeText
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: entry.modelData.dir ? "›"
                                : root.humanSize(entry.modelData.size) + (entryHover.hovered ? "   " + qsTr("Download") : "")
                            color: entryHover.hovered ? Theme.text : Theme.dim
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                        }
                        HoverHandler { id: entryHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler {
                            onTapped: {
                                const path = root.folderPath === "" ? entry.modelData.name
                                                                    : root.folderPath + "/" + entry.modelData.name
                                if (entry.modelData.dir)
                                    root.openFolder(path)
                                else
                                    Backend.fetchRemoteFile(root.deviceId, path)
                            }
                        }
                    }
                }
            }
        }

        // ---- Transfers with this device ------------------------------------
        Item {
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
                spacing: 8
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

        Column {
            id: transferList
            width: parent.width
            spacing: 8

            // Rows of other devices are kept in the model and simply not
            // drawn; a Column gives an invisible child no space.
            Repeater {
                id: transfers
                model: Backend.transfers

                delegate: Rectangle {
                    id: item

                    required property int transferId
                    required property string deviceId
                    required property string filename
                    required property real received
                    required property real total
                    required property real progress
                    required property int transferState
                    required property string detail
                    required property bool incoming
                    required property real speed
                    required property int eta

                    visible: item.deviceId === root.deviceId
                    width: transferList.width
                    height: 70
                    radius: 12
                    color: Theme.pill

                    readonly property color stateColor:
                        item.transferState === 1 ? Theme.ok
                      : item.transferState === 2 ? Theme.bad
                      : item.transferState === 3 ? Theme.dim
                      : Theme.text
                    readonly property bool active: item.transferState === 0 || item.transferState === 3

                    MazeIcon {
                        id: dirIcon
                        anchors.left: parent.left
                        anchors.leftMargin: 16
                        anchors.top: parent.top
                        anchors.topMargin: 15
                        width: 16
                        height: 16
                        name: "upload"
                        rotation: item.incoming ? 180 : 0
                        color: item.stateColor
                    }

                    Text {
                        anchors.left: dirIcon.right
                        anchors.leftMargin: 10
                        anchors.right: rightRow.left
                        anchors.rightMargin: 14
                        anchors.verticalCenter: dirIcon.verticalCenter
                        textFormat: Text.PlainText   // peer-supplied: never interpret markup
                        text: item.filename
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 13
                        elide: Text.ElideMiddle
                    }

                    Row {
                        id: rightRow
                        anchors.right: parent.right
                        anchors.rightMargin: 14
                        anchors.verticalCenter: dirIcon.verticalCenter
                        spacing: 12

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

                        MazeButton {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: item.transferState === 1 && item.incoming && item.detail !== ""
                            text: qsTr("Open")
                            onClicked: Backend.openReceived(item.detail)
                        }
                        MazeButton {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: item.transferState === 1 && item.incoming && item.detail !== ""
                            text: qsTr("Show in folder")
                            onClicked: Backend.showReceivedInFolder(item.detail)
                        }
                        MazeButton {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: item.active
                            text: qsTr("Cancel")
                            destructive: true
                            onClicked: Backend.cancelTransfer(item.transferId)
                        }
                    }

                    // Stays full once finished, so a completed row reads as
                    // a full bar rather than an empty one.
                    Rectangle {
                        id: track
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 16
                        anchors.rightMargin: 16
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 24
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
                        anchors.right: parent.right
                        anchors.rightMargin: 16
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 7
                        elide: Text.ElideMiddle
                        textFormat: Text.PlainText   // peer-supplied: never interpret markup
                        text: item.detail !== "" ? item.detail
                            : item.incoming ? qsTr("Received") : qsTr("Sent")
                        color: Theme.faint
                        font.family: Theme.fontMono
                        font.pixelSize: 10
                    }
                }
            }
        }

        Text {
            width: parent.width
            visible: transferList.height <= 0
            horizontalAlignment: Text.AlignHCenter
            topPadding: 18
            wrapMode: Text.WordWrap
            text: qsTr("Nothing sent or received yet. Files you send or accept appear here while they move, and stay until you clear them.")
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 12
            lineHeight: 1.4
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
}
