import QtQuick
import MazeConnect.App

/**
 * One setting: what it is, a sentence on what it does, and its control on
 * the right (a Toggle, a button, a set of choices).
 *
 * The description wraps under the title instead of beside the control, so a
 * long explanation never squeezes the switch off the edge of a narrow window.
 * `extra` holds anything that belongs under the description — a delay
 * picker, a key code.
 */
Rectangle {
    id: root

    property string icon: ""
    property string title: ""
    property string description: ""
    property alias control: controlRow.data
    property alias extra: extraColumn.data

    width: parent ? parent.width : 400
    implicitHeight: Math.max(textColumn.implicitHeight, controlRow.implicitHeight) + 32
    radius: 14
    color: Theme.pill
    border.width: 1
    border.color: Theme.hairline

    MazeIcon {
        id: iconItem
        visible: root.icon !== ""
        anchors.left: parent.left
        anchors.leftMargin: 18
        anchors.top: parent.top
        anchors.topMargin: 17
        width: 18
        height: 18
        name: root.icon
        color: Theme.dim
    }

    Column {
        id: textColumn
        anchors.left: root.icon !== "" ? iconItem.right : parent.left
        anchors.leftMargin: root.icon !== "" ? 14 : 18
        anchors.right: controlRow.left
        anchors.rightMargin: 18
        anchors.top: parent.top
        anchors.topMargin: 16
        spacing: 5

        Text {
            width: parent.width
            text: root.title
            color: Theme.text
            font.family: Theme.fontSans
            font.pixelSize: 14
            font.weight: Font.DemiBold
            wrapMode: Text.WordWrap
        }

        Text {
            width: parent.width
            visible: text !== ""
            text: root.description
            color: Theme.dim
            font.family: Theme.fontSans
            font.pixelSize: 12
            lineHeight: 1.4
            wrapMode: Text.WordWrap
        }

        Column {
            id: extraColumn
            width: parent.width
            spacing: 8
            topPadding: children.length > 0 ? 6 : 0
        }
    }

    Row {
        id: controlRow
        anchors.right: parent.right
        anchors.rightMargin: 18
        anchors.top: parent.top
        anchors.topMargin: 16
        spacing: 8
    }
}
