import QtQuick
import MazeConnect.App

/**
 * A linked device in the sidebar: what it is, its name, and one line on how
 * it is doing — the battery when there is one, else whether it is reachable.
 *
 * The sidebar is a list of devices, not of features: everything this app does
 * is done *to* a device, so the device is what you pick first.
 */
Item {
    id: root

    /// One entry of Main.devices.
    property var device: ({})
    property bool current: false
    /// Transfers in flight with this device.
    property int busy: 0

    signal clicked()

    readonly property bool connected: device.connected === true
    readonly property bool ringing: device.ringing === true

    width: parent ? parent.width : 208
    height: 56

    Rectangle {
        anchors.fill: parent
        radius: 12
        color: root.current ? Theme.navActive
             : hover.hovered ? Theme.pill : "transparent"
        border.width: root.current ? 1 : 0
        border.color: Theme.hairline
        Behavior on color { ColorAnimation { duration: 120 } }
    }

    // The device's kind, in a round well, with a dot for whether it is
    // reachable right now.
    Rectangle {
        id: well
        anchors.left: parent.left
        anchors.leftMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        width: 36
        height: 36
        radius: 18
        color: Theme.pill
        border.width: 1
        border.color: root.ringing ? Theme.warn : Theme.hairline

        MazeIcon {
            anchors.centerIn: parent
            width: 18
            height: 18
            name: root.device.kind === "computer" ? "computer" : "phone"
            color: root.connected ? Theme.text : Theme.faint
        }

        Rectangle {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: -1
            anchors.bottomMargin: -1
            width: 11
            height: 11
            radius: 5.5
            color: root.ringing ? Theme.warn : root.connected ? Theme.ok : Theme.unknown
            border.width: 2
            border.color: Theme.panel
        }
    }

    Column {
        anchors.left: well.right
        anchors.leftMargin: 11
        anchors.right: busyBadge.visible ? busyBadge.left : parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        spacing: 3

        Text {
            width: parent.width
            textFormat: Text.PlainText   // peer-supplied
            text: root.device.name || ""
            color: root.current || hover.hovered ? Theme.text : Qt.lighter(Theme.dim, 1.15)
            font.family: Theme.fontSans
            font.pixelSize: 13
            font.weight: root.current ? Font.DemiBold : Font.Normal
            elide: Text.ElideRight
        }

        Text {
            width: parent.width
            text: {
                if (root.ringing)
                    return qsTr("Ringing")
                if (!root.connected)
                    return qsTr("Not reachable")
                const b = root.device.battery
                if (b !== undefined && b >= 0)
                    return (root.device.charging ? "⚡ " : "") + qsTr("%1%").arg(b)
                return qsTr("Linked")
            }
            color: root.ringing ? Theme.warn
                 : !root.connected ? Theme.faint
                 : root.device.battery !== undefined && root.device.battery >= 0
                   && root.device.battery <= 15 && !root.device.charging ? Theme.bad
                 : Theme.dim
            font.family: Theme.fontMono
            font.pixelSize: 10
            elide: Text.ElideRight
        }
    }

    // Files moving to or from it.
    Rectangle {
        id: busyBadge
        visible: root.busy > 0
        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        width: busyRow.implicitWidth + 12
        height: 20
        radius: 10
        color: Theme.pillHover

        Row {
            id: busyRow
            anchors.centerIn: parent
            spacing: 3
            MazeIcon {
                anchors.verticalCenter: parent.verticalCenter
                width: 11
                height: 11
                name: "transfers"
                color: Theme.text
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: root.busy
                color: Theme.text
                font.family: Theme.fontMono
                font.pixelSize: 10
            }
        }
    }

    activeFocusOnTab: true
    Keys.onReturnPressed: root.clicked()
    Keys.onSpacePressed: root.clicked()

    Rectangle {
        anchors.fill: parent
        radius: 12
        color: "transparent"
        border.width: 1
        border.color: Theme.text
        visible: root.activeFocus
    }

    HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
    TapHandler { onTapped: root.clicked() }
}
