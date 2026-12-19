pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * The sections of one page — a device's Overview, Files, Permissions… — as a
 * row of labels with an underline under the current one.
 *
 * `model` is a list of { key, label, badge? }; `current` holds a key rather
 * than an index, so a tab that comes and goes (Media, only for a computer
 * that shares it) does not shift what the others mean.
 */
Item {
    id: root

    property var model: []
    property string current: ""
    signal picked(string key)

    implicitHeight: 38

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.hairline
    }

    Row {
        id: row
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        spacing: 26

        Repeater {
            model: root.model

            Item {
                id: tab
                required property var modelData
                readonly property bool isCurrent: root.current === modelData.key

                width: label.implicitWidth + (badge.visible ? badge.width + 7 : 0)
                height: row.height

                Text {
                    id: label
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: -2
                    text: tab.modelData.label
                    color: tab.isCurrent || hover.hovered ? Theme.text : Theme.dim
                    font.family: Theme.fontSans
                    font.pixelSize: 13
                    font.weight: tab.isCurrent ? Font.DemiBold : Font.Normal
                    Behavior on color { ColorAnimation { duration: 120 } }
                }

                Rectangle {
                    id: badge
                    visible: (tab.modelData.badge || 0) > 0
                    anchors.left: label.right
                    anchors.leftMargin: 7
                    anchors.verticalCenter: label.verticalCenter
                    width: Math.max(16, badgeText.implicitWidth + 8)
                    height: 16
                    radius: 8
                    color: Theme.pillHover
                    Text {
                        id: badgeText
                        anchors.centerIn: parent
                        text: tab.modelData.badge || 0
                        color: Theme.text
                        font.family: Theme.fontMono
                        font.pixelSize: 9
                    }
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 2
                    radius: 1
                    color: Theme.text
                    visible: tab.isCurrent
                }

                HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
                TapHandler { onTapped: root.picked(tab.modelData.key) }
            }
        }
    }
}
