pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Window
import MazeConnect.App

/**
 * One linked device: everything this computer can do with it, on one page.
 *
 * At the top, the device and how it is doing; under that, the things people
 * come here to do (send files, ring it, lock it…) as large actions; then its
 * sections — Overview, Files, and for another computer its Media and
 * Commands — and last, what it is allowed to do here.
 *
 * The page stays alive while its device's reading refreshes, and only its
 * bindings move. The old dashboard rebuilt every card on each refresh, which
 * closed whatever was open on it: the file picker, the folder being browsed,
 * the media panel.
 */
Item {
    id: root

    /// The device's entry in Main.devices, or null.
    property var device: null

    signal pickFiles(string deviceId)
    signal pickFolder(string deviceId)
    signal sendTextRequested(string deviceId, string name)
    signal dropped(string deviceId, var urls)

    readonly property string deviceId: device ? device.deviceId : ""
    readonly property string name: device ? device.name : ""
    readonly property bool isKde: device !== null && device.source === "kde"
    readonly property bool isComputer: device !== null && device.source === "maze" && device.kind === "computer"
    readonly property bool isPhone: device !== null && device.source === "maze" && device.kind === "phone"
    readonly property bool connected: device !== null && device.connected === true

    /// The full record behind the entry: one of Backend.phones,
    /// Backend.computers or Backend.kdeConnectDevices.
    readonly property var record: {
        const list = isKde ? Backend.kdeConnectDevices
                   : isComputer ? Backend.computers
                   : Backend.phones
        for (const d of list)
            if (d.deviceId === deviceId)
                return d
        return ({})
    }
    readonly property var status: record.status || ({})

    readonly property bool canFiles: connected && (isKde ? record.canShare === true : record.canFiles === true)
    readonly property bool canFolder: canFiles && !isKde
    readonly property bool canText: connected && (isKde ? record.canShare === true : isPhone && record.canOpen === true)
    readonly property bool canClipboard: connected && (isKde ? record.canClipboard === true
                                                     : isComputer ? record.canClipboard === true
                                                     : record.canOpen === true)

    property string tab: "overview"
    property real now: Date.now()

    // Another device: back to its overview.
    onDeviceIdChanged: tab = "overview"

    // On screen means this page is showing *and* the window is. The item
    // stays "visible" while the window sits hidden in the tray, and polling a
    // phone every few seconds for a window nobody can see is waste.
    readonly property bool onScreen: visible && Window.window !== null && Window.window.visible
    onOnScreenChanged: {
        Backend.dashboardVisible = onScreen
        if (onScreen && isKde)
            Backend.refreshKdeConnect()
    }
    Component.onDestruction: Backend.dashboardVisible = false

    // Keeps "updated 12 s ago" honest, only while someone is looking.
    Timer {
        interval: 1000
        repeat: true
        running: root.onScreen
        onTriggered: root.now = Date.now()
    }

    function sendClipboard() {
        if (isKde)
            Backend.kdeConnectSendClipboard(deviceId)
        else if (isComputer)
            Backend.pushClipboardTo(deviceId)
        else
            Backend.sendClipboardTo(deviceId)
    }

    readonly property var tabs: {
        const t = [{ key: "overview", label: qsTr("Overview") },
                   { key: "files", label: qsTr("Files"),
                     badge: Backend.transfers.activeCount >= 0
                            ? Backend.transfers.activeCountFor(deviceId) : 0 }]
        if (isComputer && record.canMedia === true)
            t.push({ key: "media", label: qsTr("Media") })
        if (isComputer && (record.canCommands === true || (record.commands || []).length > 0))
            t.push({ key: "commands", label: qsTr("Commands") })
        t.push({ key: "access", label: qsTr("Permissions") })
        return t
    }
    // A tab that went away (the computer stopped sharing its media) falls
    // back to the overview instead of showing nothing.
    onTabsChanged: {
        for (const t of tabs)
            if (t.key === tab)
                return
        tab = "overview"
    }

    // ---- Drop anywhere ---------------------------------------------------
    // Files and folders dropped anywhere on the page go to this device, as
    // one batch: the other side is asked once.
    DropArea {
        id: drop
        anchors.fill: parent
        enabled: root.canFiles
        keys: ["text/uri-list"]
        onDropped: (event) => {
            root.dropped(root.deviceId, event.urls)
            event.acceptProposedAction()
        }
    }

    // ---- Header ----------------------------------------------------------
    Item {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 86

        Rectangle {
            id: well
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: 66
            height: 66
            radius: 33
            color: Theme.pill
            border.width: 1
            border.color: root.device && root.device.ringing ? Theme.warn : Theme.panelBorder

            MazeIcon {
                anchors.centerIn: parent
                width: 30
                height: 30
                name: root.device && root.device.kind === "computer" ? "computer" : "phone"
                color: root.connected ? Theme.text : Theme.faint
            }

            // The phone that is ringing is the one the eye should land on.
            SequentialAnimation on scale {
                running: root.device !== null && root.device.ringing === true
                loops: Animation.Infinite
                alwaysRunToEnd: true
                NumberAnimation { to: 1.07; duration: 380; easing.type: Easing.InOutSine }
                NumberAnimation { to: 1.0; duration: 380; easing.type: Easing.InOutSine }
            }
        }

        Column {
            anchors.left: well.right
            anchors.leftMargin: 18
            anchors.right: battery.visible ? battery.left : parent.right
            anchors.rightMargin: 18
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6

            Row {
                width: parent.width
                spacing: 12

                Text {
                    id: nameText
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width - stateChip.width - 12)
                    textFormat: Text.PlainText   // peer-supplied
                    text: root.name
                    color: Theme.text
                    font.family: Theme.fontSans
                    font.pixelSize: 24
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Chip {
                    id: stateChip
                    anchors.verticalCenter: parent.verticalCenter
                    readonly property bool ringing: root.device !== null && root.device.ringing === true
                    icon: ringing ? "bell"
                        : root.record.controlling ? "mouse"
                        : root.connected ? "link" : "offline"
                    tone: ringing || root.record.controlling ? 2 : root.connected ? 1 : -1
                    text: ringing ? qsTr("Ringing")
                        : root.record.controlling ? qsTr("Controlling")
                        : root.connected ? qsTr("Linked")
                        : qsTr("Not reachable")
                }
            }

            Text {
                width: parent.width
                textFormat: Text.PlainText
                text: root.subtitle
                visible: text !== ""
                color: Theme.dim
                font.family: Theme.fontMono
                font.pixelSize: 11
                elide: Text.ElideRight
            }
        }

        // The battery, when the device has one, as the suite's ring.
        Item {
            id: battery
            readonly property int level: root.device ? root.device.battery : -1
            visible: level >= 0
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: 66
            height: 66

            BatteryGauge {
                anchors.fill: parent
                thickness: 5
                caption: false
                level: battery.level
                charging: root.device !== null && root.device.charging === true
                dimmed: !root.connected
            }
        }
    }

    function uptime(ms) {
        if (ms === undefined) return ""
        const minutes = Math.floor(ms / 60000)
        const days = Math.floor(minutes / 1440)
        const hours = Math.floor((minutes % 1440) / 60)
        if (days > 0) return qsTr("up %1 d %2 h").arg(days).arg(hours)
        if (hours > 0) return qsTr("up %1 h %2 min").arg(hours).arg(minutes % 60)
        return qsTr("up %1 min").arg(minutes)
    }

    readonly property string subtitle: {
        const parts = []
        if (isKde) {
            parts.push(qsTr("KDE Connect"))
        } else if (isComputer) {
            if (status.hostname) parts.push(status.hostname)
        } else {
            const maker = status.manufacturer || ""
            const model = status.model || ""
            // "samsung SM-S918B" reads better than "SM-S918B" alone, but a
            // model that already starts with the maker should not repeat it.
            if (model !== "")
                parts.push(maker !== "" && !model.toLowerCase().startsWith(maker.toLowerCase())
                           ? maker.charAt(0).toUpperCase() + maker.slice(1) + " " + model
                           : model)
            if (status.android) parts.push(qsTr("Android %1").arg(status.android))
            if (status.uptimeMs !== undefined) parts.push(uptime(status.uptimeMs))
        }
        return parts.join("  ·  ")
    }

    // ---- Actions ---------------------------------------------------------
    Flow {
        id: actions
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.topMargin: 16
        spacing: 10

        // As many to a row as there are actions, down to 88 px a tile, so a
        // phone's six still fit one row in the smallest window.
        readonly property int shown: {
            let n = 0
            for (const c of children)
                if (c.visible) n += 1
            return Math.max(1, n)
        }
        readonly property int perRow: Math.max(1, Math.min(shown, Math.floor((width + spacing) / (88 + spacing))))
        readonly property real tileWidth: Math.min(170, (width - spacing * (perRow - 1)) / perRow)

        ActionTile {
            width: actions.tileWidth
            icon: "upload"
            label: qsTr("Send files")
            enabled: root.canFiles
            onClicked: root.pickFiles(root.deviceId)
        }
        ActionTile {
            visible: !root.isKde
            width: actions.tileWidth
            icon: "folder"
            label: qsTr("Send a folder")
            enabled: root.canFolder
            onClicked: root.pickFolder(root.deviceId)
        }
        ActionTile {
            visible: !root.isComputer
            width: actions.tileWidth
            icon: "message"
            label: qsTr("Send text")
            enabled: root.canText
            onClicked: root.sendTextRequested(root.deviceId, root.name)
        }
        ActionTile {
            width: actions.tileWidth
            icon: "clipboard"
            label: qsTr("Clipboard")
            enabled: root.canClipboard
            onClicked: root.sendClipboard()
        }
        ActionTile {
            visible: root.isPhone || (root.isKde && root.record.canRing === true)
            width: actions.tileWidth
            readonly property bool ringing: root.device !== null && root.device.ringing === true
            icon: "bell"
            label: ringing ? qsTr("Stop ringing") : qsTr("Ring")
            active: ringing
            enabled: root.connected && root.record.canRing === true
            onClicked: {
                if (root.isKde)
                    Backend.kdeConnectRing(root.deviceId)
                else if (ringing)
                    Backend.stopRinging(root.deviceId)
                else
                    Backend.ringPhone(root.deviceId)
            }
        }
        ActionTile {
            visible: root.isPhone
            width: actions.tileWidth
            icon: "lock"
            label: qsTr("Lock")
            enabled: root.connected && root.record.canLock === true
            onClicked: Backend.lockPhone(root.deviceId)
        }
        ActionTile {
            visible: root.isKde && root.record.canPing === true
            width: actions.tileWidth
            icon: "scan"
            label: qsTr("Ping")
            enabled: root.connected
            onClicked: Backend.kdeConnectPing(root.deviceId)
        }
        ActionTile {
            visible: root.isComputer
            width: actions.tileWidth
            icon: "inbox"
            label: qsTr("Shared folder")
            enabled: root.connected && root.record.canFolder === true
            onClicked: {
                root.tab = "files"
                files.browse()
            }
        }
        ActionTile {
            visible: root.isComputer && root.record.canMedia === true
            width: actions.tileWidth
            icon: "music"
            label: qsTr("Media")
            enabled: root.connected
            onClicked: root.tab = "media"
        }
    }

    // ---- Sections --------------------------------------------------------
    TabStrip {
        id: tabStrip
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: actions.bottom
        anchors.topMargin: 20
        model: root.tabs
        current: root.tab
        onPicked: (key) => root.tab = key
    }

    Item {
        id: pages
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: tabStrip.bottom
        anchors.topMargin: 16
        anchors.bottom: parent.bottom

        DeviceOverview {
            anchors.fill: parent
            visible: root.tab === "overview"
            view: root
        }
        DeviceFiles {
            id: files
            anchors.fill: parent
            visible: root.tab === "files"
            view: root
        }
        DeviceMedia {
            anchors.fill: parent
            visible: root.tab === "media"
            view: root
        }
        DeviceCommands {
            anchors.fill: parent
            visible: root.tab === "commands"
            view: root
        }
        DevicePermissions {
            anchors.fill: parent
            visible: root.tab === "access"
            view: root
        }
    }

    // ---- Drop overlay ----------------------------------------------------
    Rectangle {
        anchors.fill: parent
        anchors.topMargin: 8
        visible: drop.containsDrag
        z: 20
        radius: 18
        color: Qt.rgba(0.02, 0.02, 0.03, 0.88)
        border.width: 2
        border.color: Theme.ok

        Column {
            anchors.centerIn: parent
            spacing: 12
            MazeIcon {
                anchors.horizontalCenter: parent.horizontalCenter
                width: 38
                height: 38
                name: "upload"
                color: Theme.ok
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                textFormat: Text.PlainText
                text: qsTr("Drop to send to %1").arg(root.name)
                color: Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("It is asked once for everything you drop.")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 12
            }
        }
    }
}
