import QtQuick
import MazeConnect.App

/**
 * One of the large actions at the top of a device's page: Send files, Ring,
 * Lock…
 *
 * Bigger than a MazeButton on purpose. These are the things a person opens
 * the device's page to do, so they are the first thing the eye finds, and an
 * icon above the label keeps a row of five scannable at any window width.
 */
Item {
    id: root

    property string icon: ""
    property string label: ""
    /// Drawn lit: the action is in progress (the phone is ringing).
    property bool active: false
    property bool destructive: false

    signal clicked()

    implicitWidth: 112
    implicitHeight: 82
    opacity: enabled ? 1.0 : 0.32

    readonly property color accent: root.active ? Theme.warn
                                  : root.destructive && hover.hovered ? Theme.bad
                                  : Theme.text

    Rectangle {
        anchors.fill: parent
        radius: 14
        color: root.active ? Qt.rgba(0.88, 0.69, 0.40, 0.14)
             : tap.pressed ? Qt.rgba(1, 1, 1, 0.16)
             : hover.hovered && root.enabled ? Theme.pillHover : Theme.pill
        border.width: 1
        border.color: root.active ? Theme.warn
                    : hover.hovered && root.enabled ? Theme.panelBorder : Theme.hairline
        Behavior on color { ColorAnimation { duration: 120 } }
        Behavior on border.color { ColorAnimation { duration: 120 } }
    }

    Column {
        anchors.centerIn: parent
        spacing: 9

        MazeIcon {
            anchors.horizontalCenter: parent.horizontalCenter
            name: root.icon
            color: root.accent
            width: 22
            height: 22
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(implicitWidth, root.width - 12)
            horizontalAlignment: Text.AlignHCenter
            text: root.label
            color: root.accent
            font.family: Theme.fontSans
            font.pixelSize: 12
            elide: Text.ElideRight
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 14
        color: "transparent"
        border.width: 1
        border.color: Theme.text
        visible: root.activeFocus
    }

    activeFocusOnTab: true
    Keys.onReturnPressed: if (enabled) root.clicked()
    Keys.onSpacePressed: if (enabled) root.clicked()

    HoverHandler { id: hover; cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor }
    TapHandler { id: tap; onTapped: root.clicked() }
}
