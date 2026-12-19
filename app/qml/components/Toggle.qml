import QtQuick
import MazeConnect.App

/**
 * An on/off switch.
 *
 * Replaces the "● On" / "○ Off" buttons the settings used to be made of: a
 * button whose label is its state reads as an action ("turn on"), and the
 * two meanings were easy to confuse. A switch says which it is by position,
 * and by colour as a second signal.
 */
Item {
    id: root

    property bool checked: false
    signal toggled()

    implicitWidth: 42
    implicitHeight: 24
    opacity: enabled ? 1.0 : 0.35

    activeFocusOnTab: true
    Keys.onSpacePressed: root.toggled()
    Keys.onReturnPressed: root.toggled()

    Rectangle {
        id: track
        anchors.fill: parent
        radius: height / 2
        color: root.checked ? Qt.rgba(0.34, 0.76, 0.44, 0.32) : Theme.pill
        border.width: 1
        border.color: root.checked ? Theme.ok
                    : hover.hovered ? Theme.panelBorder : Theme.hairline
        Behavior on color { ColorAnimation { duration: 140 } }
        Behavior on border.color { ColorAnimation { duration: 140 } }
    }

    Rectangle {
        width: root.height - 6
        height: width
        radius: width / 2
        anchors.verticalCenter: parent.verticalCenter
        x: root.checked ? root.width - width - 3 : 3
        color: root.checked ? Theme.text : Theme.dim
        Behavior on x { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
        Behavior on color { ColorAnimation { duration: 140 } }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: height / 2
        color: "transparent"
        border.width: 1
        border.color: Theme.text
        visible: root.activeFocus
    }

    HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
    TapHandler { onTapped: root.toggled() }
}
