pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Window
import QtQuick.Controls.Basic as Controls
import MazeConnect.App

/**
 * The interface language, as a drop-down: "System default" and the twenty
 * Maze languages, each in its own name. Twenty-one pills took half the
 * General page for a choice made once; a field that opens a list keeps it to
 * one line. Below it, a note that a new choice applies at the next start,
 * and a link for reporting a translation.
 */
Column {
    id: root

    spacing: 10

    // The window this sits in, to tell which side of the field has room.
    readonly property var win: Window.window

    // [{code, native, script}] with "System default" first.
    readonly property var entries: {
        const out = [{ code: "system", native: qsTr("System default"), script: "" }]
        for (const l of Language.languages)
            out.push(l)
        return out
    }

    readonly property var current: {
        for (const e of entries)
            if (e.code === Language.setting)
                return e
        return entries[0]
    }

    // ---- The field ----------------------------------------------------------
    Rectangle {
        id: field
        width: Math.min(root.width, 360)
        height: 40
        radius: Theme.radiusPill
        color: popup.opened ? Theme.pillHover : hover.hovered ? Theme.pillHover : Theme.pill
        border.width: 1
        border.color: popup.opened || field.activeFocus ? Theme.text
                    : hover.hovered ? Theme.panelBorder : Theme.hairline
        Behavior on color { ColorAnimation { duration: 120 } }

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.right: chevron.left
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            horizontalAlignment: Text.AlignLeft
            text: root.current.native
            color: Theme.text
            font.family: Theme.fontSans
            font.pixelSize: 13
            elide: Text.ElideRight
        }

        MazeIcon {
            id: chevron
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            width: 14
            height: 14
            name: "chevron"
            rotation: popup.opened ? -90 : 90
            color: Theme.dim
            Behavior on rotation { NumberAnimation { duration: 140 } }
        }

        activeFocusOnTab: true
        Keys.onReturnPressed: popup.open()
        Keys.onSpacePressed: popup.open()
        Keys.onUpPressed: root.step(-1)
        Keys.onDownPressed: root.step(1)

        HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: popup.opened ? popup.close() : popup.open() }
    }

    function openList() {
        popup.open()
    }

    function step(delta) {
        const i = entries.indexOf(current)
        const next = Math.max(0, Math.min(entries.length - 1, i + delta))
        Language.setting = entries[next].code
    }

    // ---- The list -------------------------------------------------------------
    Controls.Popup {
        id: popup
        parent: field
        width: field.width
        property real room: 340
        height: Math.min(list.contentHeight + 12, 340, room)

        // Below the field when the list fits there, else above it; when it
        // fits on neither side, on the roomier one, shortened to fit. It
        // never slides over the field it belongs to.
        onAboutToShow: {
            const win = root.win
            const want = Math.min(list.contentHeight + 12, 340)
            const top = field.mapToItem(null, 0, 0).y
            const below = win ? win.height - top - field.height - 18 : want
            const above = top - 18
            const down = below >= want || below >= above
            room = Math.max(120, down ? below : above)
            y = down ? field.height + 6 : -Math.min(want, room) - 6
        }
        padding: 6
        margins: 12
        focus: true
        closePolicy: Controls.Popup.CloseOnEscape | Controls.Popup.CloseOnPressOutside

        onOpened: list.positionViewAtIndex(root.entries.indexOf(root.current), ListView.Center)

        background: Rectangle {
            radius: 14
            color: "#101014"
            border.width: 1
            border.color: Theme.panelBorder
        }

        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 110 }
        }
        exit: Transition {
            NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 90 }
        }

        contentItem: ListView {
            id: list
            clip: true
            model: root.entries
            boundsBehavior: Flickable.StopAtBounds
            spacing: 1

            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                readonly property bool chosen: modelData.code === Language.setting
                // A thin line where the script changes, as the website
                // groups them.
                readonly property bool newGroup: index > 0
                    && root.entries[index - 1].script !== modelData.script

                width: ListView.view.width
                height: 34 + (newGroup ? 7 : 0)
                color: "transparent"

                Rectangle {
                    visible: row.newGroup
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    anchors.top: parent.top
                    anchors.topMargin: 3
                    height: 1
                    color: Theme.hairline
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 34
                    radius: 9
                    color: row.chosen ? Qt.rgba(1, 1, 1, 0.12)
                         : rowHover.hovered ? Theme.pillHover : "transparent"

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.right: check.left
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        // Arabic and Persian names would otherwise right-
                        // align themselves and break the column.
                        horizontalAlignment: Text.AlignLeft
                        text: row.modelData.native
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 13
                        font.weight: row.chosen ? Font.DemiBold : Font.Normal
                        elide: Text.ElideRight
                    }

                    MazeIcon {
                        id: check
                        visible: row.chosen
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        width: 14
                        height: 14
                        name: "check"
                        color: Theme.ok
                    }

                    HoverHandler { id: rowHover; cursorShape: Qt.PointingHandCursor }
                    TapHandler {
                        onTapped: {
                            Language.setting = row.modelData.code
                            popup.close()
                        }
                    }
                }
            }
        }
    }

    Text {
        width: root.width
        wrapMode: Text.WordWrap
        text: qsTr("A new language applies the next time Maze Connect starts.")
              + "\n"
              + qsTr("Spotted a wrong or awkward translation? Please let us know — every report helps.")
        color: Theme.dim
        font.family: Theme.fontSans
        font.pixelSize: 12
        lineHeight: 1.45
    }

    MazeButton {
        text: qsTr("Report a translation issue")
        glyph: "↗"
        onClicked: Qt.openUrlExternally(Language.reportUrl)
    }
}
