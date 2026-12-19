pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import MazeConnect.App

/**
 * The commands another computer offers this one, run from here.
 *
 * Only labels arrive: what each one actually runs is in that computer's own
 * allow-list, and it never takes arguments from here. An entry marked to
 * confirm asks first.
 */
Flickable {
    id: root

    property var view: null

    readonly property string deviceId: view ? view.deviceId : ""
    readonly property var commands: view ? (view.record.commands || []) : []
    readonly property var running: view ? (view.record.running || []) : []
    property string lastResult: ""
    property bool lastFailed: false

    onDeviceIdChanged: lastResult = ""
    onVisibleChanged: if (visible && view && view.connected) Backend.requestRemoteCommands(deviceId)

    contentHeight: column.implicitHeight + 10
    clip: true
    boundsBehavior: Flickable.StopAtBounds

    Connections {
        target: Backend
        function onRemoteCommandFinished(deviceId, commandId, exitCode, output, error) {
            if (deviceId !== root.deviceId)
                return
            root.lastFailed = error !== "" || exitCode !== 0
            root.lastResult = error !== "" ? error
                            : qsTr("%1 · exit %2").arg(commandId).arg(exitCode)
                              + (output !== "" ? "\n" + output.slice(-600) : "")
        }
    }

    MessageDialog {
        id: confirmRun
        property string commandId: ""
        property string label: ""
        text: qsTr("Run “%1” on %2?").arg(label).arg(root.view ? root.view.name : "")
        buttons: MessageDialog.Ok | MessageDialog.Cancel
        onAccepted: Backend.runRemoteCommand(root.deviceId, commandId)
    }

    Column {
        id: column
        width: root.width
        spacing: 14

        Item {
            width: parent.width
            height: refreshButton.height

            Text {
                anchors.left: parent.left
                anchors.right: refreshButton.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                text: qsTr("What %1 lets this computer run. Its allow-list decides what each one does.").arg(root.view ? root.view.name : "")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 12
            }

            MazeButton {
                id: refreshButton
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Refresh")
                enabled: root.view !== null && root.view.connected
                onClicked: Backend.requestRemoteCommands(root.deviceId)
            }
        }

        Flow {
            id: grid
            width: parent.width
            spacing: 10
            visible: root.commands.length > 0
            readonly property int perRow: Math.max(2, Math.floor((width + spacing) / (170 + spacing)))
            readonly property real tileWidth: (width - spacing * (perRow - 1)) / perRow

            Repeater {
                model: root.commands
                delegate: ActionTile {
                    required property var modelData
                    readonly property bool busy: root.running.indexOf(modelData.id) >= 0
                    width: grid.tileWidth
                    height: 74
                    icon: "terminal"
                    label: busy ? qsTr("%1 …").arg(modelData.label) : modelData.label
                    active: busy
                    enabled: root.view !== null && root.view.connected && !busy
                    onClicked: {
                        if (modelData.confirm) {
                            confirmRun.commandId = modelData.id
                            confirmRun.label = modelData.label
                            confirmRun.open()
                        } else {
                            Backend.runRemoteCommand(root.deviceId, modelData.id)
                        }
                    }
                }
            }
        }

        Text {
            width: parent.width
            visible: root.commands.length === 0
            topPadding: 16
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: root.view && root.view.record.commandsError
                  ? root.view.record.commandsError
                  : qsTr("No commands defined on %1.").arg(root.view ? root.view.name : "")
            color: Theme.faint
            font.family: Theme.fontSans
            font.pixelSize: 12
        }

        // The last answer, as that computer sent it.
        Rectangle {
            width: parent.width
            visible: root.lastResult !== ""
            height: resultText.implicitHeight + 28
            radius: 12
            color: "#0E0E12"
            border.width: 1
            border.color: root.lastFailed ? Theme.bad : Theme.hairline

            Text {
                id: resultText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 12
                elide: Text.ElideRight
                textFormat: Text.PlainText
                text: root.lastResult
                color: Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 11
            }
        }
    }
}
