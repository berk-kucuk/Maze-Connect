pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Window
import MazeConnect.App

/**
 * Frameless shell, matching maze-control-center and maze-welcome.
 *
 * The window has no Plasma decoration: the rounded glass panel *is* the
 * window edge, and TitleBar supplies the drag handle and the window
 * buttons.
 *
 * The layout is built around devices. The sidebar lists the phones and
 * computers linked to this one; picking one opens its page, and everything
 * this app does — files, text, ringing, locking, its media and commands, what
 * it may do here — is on that page. What used to be pages of their own
 * (Dashboard, Transfers, Commands, Guard) were features looking for a device
 * to act on; Guard in particular switched *this* computer's hardware, which
 * is maze-tools' job and has nothing to do with a linked device.
 *
 * Only three things are not about one device: pairing a new one, the
 * activity log, and the app's settings. They sit below the devices.
 */
Window {
    id: root

    width: 1100
    height: 720
    minimumWidth: 900
    minimumHeight: 600
    // Shown from C++ once it is known whether this is a normal launch or the
    // autostart one (`--tray`). Starting visible and hiding afterwards let the
    // window flash on screen at every login, which is the thing autostart in
    // the tray is meant to avoid.
    visible: false
    title: qsTr("Maze Connect")

    flags: Qt.Window | Qt.FramelessWindowHint
    color: "transparent"

    // ---- Devices ----------------------------------------------------------

    /// Every paired device, in one list: Maze Connect phones, other
    /// computers, and — while the switch is on — KDE Connect devices.
    /// `source` says which backend acts on it; `kind` only how to draw it.
    readonly property var devices: {
        const out = []
        for (const p of Backend.phones) {
            const s = p.status || {}
            out.push({ source: "maze", kind: "phone", deviceId: p.deviceId, name: p.name,
                       connected: p.connected === true, ringing: p.ringing === true,
                       battery: s.batteryLevel !== undefined ? s.batteryLevel : -1,
                       charging: s.charging === true })
        }
        for (const c of Backend.computers) {
            const s = c.status || {}
            out.push({ source: "maze", kind: "computer", deviceId: c.deviceId, name: c.name,
                       connected: c.connected === true, ringing: false,
                       battery: s.batteryLevel !== undefined ? s.batteryLevel : -1,
                       charging: s.charging === true })
        }
        if (Backend.kdeConnect.enabled === true) {
            for (const k of Backend.kdeConnectDevices) {
                if (k.paired !== true)
                    continue
                out.push({ source: "kde",
                           kind: k.type === "desktop" || k.type === "laptop" ? "computer" : "phone",
                           deviceId: k.deviceId, name: k.name,
                           connected: k.reachable === true, ringing: false,
                           battery: k.battery !== undefined ? k.battery : -1,
                           charging: k.charging === true })
            }
        }
        return out
    }

    /// "device", "pair", "activity" or "settings".
    property string page: "device"
    property string selectedId: ""

    /// The selected device's entry, or null when it is gone (forgotten).
    readonly property var selected: {
        for (const d of devices)
            if (d.deviceId === selectedId)
                return d
        return null
    }

    function openDevice(deviceId) {
        selectedId = deviceId
        page = "device"
    }

    function openPage(name) {
        page = name
        if (name === "activity")
            Backend.activity.markAllSeen()
    }

    // The first device's page once there is one to show; before that, the
    // page that pairs one. A device that is forgotten while its page is open
    // hands over to the next one rather than leaving an empty page.
    function settle() {
        if (page === "device" && selected === null) {
            if (devices.length > 0)
                selectedId = devices[0].deviceId
            else
                page = "pair"
        }
    }

    // A device that was not here before — one just paired — is what the
    // user wants to see next, so its page opens by itself. Maze Connect's
    // own only: KDE Connect's list empties and refills whenever kdeconnectd
    // restarts, and that must not pull the window away from what is open.
    property var knownIds: null
    onDevicesChanged: {
        const ids = devices.map(d => d.deviceId)
        if (knownIds !== null) {
            for (const d of devices) {
                if (d.source === "maze" && knownIds.indexOf(d.deviceId) < 0) {
                    openDevice(d.deviceId)
                    break
                }
            }
        }
        knownIds = ids
        settle()
    }
    Component.onCompleted: {
        knownIds = devices.map(d => d.deviceId)
        settle()
    }

    // ---- File pickers -----------------------------------------------------
    // One of each, here, for every page. They used to live inside the device
    // cards, which the dashboard rebuilt on every status refresh — every few
    // seconds — so a picker opened from a card was destroyed with it before
    // the user could choose anything, and "Send files" did nothing.

    property string pickTarget: ""

    function pickFiles(deviceId) {
        pickTarget = deviceId
        fileDialog.open()
    }

    function pickFolder(deviceId) {
        pickTarget = deviceId
        folderDialog.open()
    }

    function sendUrls(deviceId, urls) {
        if (deviceId === "" || urls.length === 0)
            return
        const list = []
        for (const u of urls)
            list.push(u.toString())
        Backend.sendFiles(deviceId, list)
    }

    FileDialog {
        id: fileDialog
        title: qsTr("Choose files to send")
        fileMode: FileDialog.OpenFiles
        onAccepted: root.sendUrls(root.pickTarget, selectedFiles)
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a folder to send")
        onAccepted: root.sendUrls(root.pickTarget, [selectedFolder])
    }

    // ---- Keys ---------------------------------------------------------------

    // Escape closes, as it does across the suite.
    Shortcut {
        sequence: "Escape"
        onActivated: root.close()
    }

    // Ctrl+1…9 open the devices in sidebar order.
    Repeater {
        model: 9
        Item {
            id: slot
            required property int index
            Shortcut {
                sequence: "Ctrl+" + (slot.index + 1)
                onActivated: if (slot.index < root.devices.length)
                                 root.openDevice(root.devices[slot.index].deviceId)
            }
        }
    }
    Shortcut { sequence: "Ctrl+N"; onActivated: root.openPage("pair") }
    Shortcut { sequence: "Ctrl+,"; onActivated: root.openPage("settings") }

    GlassPanel {
        id: glass
        anchors.fill: parent
        anchors.margins: 1

        // ---- Sidebar -----------------------------------------------------
        Rectangle {
            id: sidebar
            width: Theme.sidebarWidth
            height: parent.height
            color: Theme.sidebarBg
            topLeftRadius: Theme.radiusPanel
            bottomLeftRadius: Theme.radiusPanel

            // The app, in one line: mark, name, and how many are linked.
            Item {
                id: brand
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 16
                anchors.topMargin: 22
                height: 50

                DragHandler {
                    target: null
                    onActiveChanged: if (active) root.startSystemMove()
                }

                Image {
                    id: mark
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    source: Theme.logoPath
                    // The mark itself as tall as the three lines beside it.
                    // It fills 644 of the image's 1024 px (172–852 across,
                    // 190–834 down), so the image is drawn larger and the
                    // transparent edge is taken back with the margins.
                    readonly property real edge: height * 172 / 1024
                    width: brandText.implicitHeight * 1024 / 644
                    height: width
                    anchors.leftMargin: -edge
                    fillMode: Image.PreserveAspectFit
                    visible: status === Image.Ready
                }

                Column {
                    id: brandText
                    anchors.left: mark.visible ? mark.right : parent.left
                    anchors.leftMargin: mark.visible ? 12 - mark.edge : 4
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2

                    Text {
                        text: qsTr("Maze Connect")
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 14
                        font.weight: Font.Bold
                    }
                    Text {
                        text: qsTr("for Maze Linux")
                        color: Theme.faint
                        font.family: Theme.fontSans
                        font.pixelSize: 10
                    }
                    Text {
                        text: Backend.connectedCount > 0
                              ? qsTr("%1 linked").arg(Backend.connectedCount)
                              : qsTr("Nothing linked")
                        color: Backend.connectedCount > 0 ? Theme.ok : Theme.faint
                        font.family: Theme.fontMono
                        font.pixelSize: 10
                    }
                }
            }

            SectionLabel {
                id: devicesLabel
                anchors.left: parent.left
                anchors.top: brand.bottom
                anchors.leftMargin: 20
                anchors.topMargin: 26
                text: qsTr("Your devices")
            }

            // The devices themselves. Scrolls on its own when there are more
            // than fit; the app entries below stay put.
            ListView {
                id: deviceList
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: devicesLabel.bottom
                anchors.bottom: appNav.top
                anchors.margins: 10
                anchors.topMargin: 10
                anchors.bottomMargin: 12
                clip: true
                spacing: 4
                boundsBehavior: Flickable.StopAtBounds
                model: root.devices

                delegate: DeviceNavItem {
                    required property var modelData
                    width: deviceList.width
                    device: modelData
                    current: root.page === "device" && root.selectedId === modelData.deviceId
                    busy: Backend.transfers.activeCount >= 0
                          ? Backend.transfers.activeCountFor(modelData.deviceId) : 0
                    onClicked: root.openDevice(modelData.deviceId)
                }

                footer: Item {
                    width: deviceList.width
                    height: 52

                    // "Add a device" sits right under the last one, where
                    // the eye already is when the list ends.
                    Rectangle {
                        anchors.fill: parent
                        anchors.topMargin: 4
                        radius: 12
                        color: root.page === "pair" ? Theme.navActive
                             : addHover.hovered ? Theme.pill : "transparent"
                        border.width: 1
                        border.color: root.page === "pair" ? Theme.hairline : "transparent"

                        Rectangle {
                            id: addWell
                            anchors.left: parent.left
                            anchors.leftMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 36
                            height: 36
                            radius: 18
                            color: "transparent"
                            border.width: 1
                            border.color: Theme.panelBorder
                            MazeIcon {
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                name: "plus"
                                color: Theme.dim
                            }
                        }
                        Text {
                            anchors.left: addWell.right
                            anchors.leftMargin: 11
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Pair a device")
                            color: root.page === "pair" || addHover.hovered ? Theme.text : Theme.dim
                            font.family: Theme.fontSans
                            font.pixelSize: 13
                        }
                        // Devices nearby, waiting to be paired.
                        Rectangle {
                            readonly property int nearby: Math.max(0, Backend.devices.count - Backend.pairedCount)
                            visible: nearby > 0
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.max(18, nearbyText.implicitWidth + 10)
                            height: 18
                            radius: 9
                            color: Theme.pillHover
                            Text {
                                id: nearbyText
                                anchors.centerIn: parent
                                text: parent.nearby
                                color: Theme.text
                                font.family: Theme.fontMono
                                font.pixelSize: 10
                            }
                        }

                        HoverHandler { id: addHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: root.openPage("pair") }
                    }
                }
            }

            // Not about one device: the log and the app's own settings.
            Column {
                id: appNav
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: identity.top
                anchors.margins: 10
                anchors.bottomMargin: 14
                spacing: 2

                Rectangle {
                    width: parent.width - 20
                    height: 1
                    anchors.horizontalCenter: parent.horizontalCenter
                    color: Theme.hairline
                }
                Item { width: 1; height: 8 }

                NavButton {
                    icon: "activity"
                    label: qsTr("Activity")
                    current: root.page === "activity"
                    badge: Backend.activity.unseen
                    onClicked: root.openPage("activity")
                }
                NavButton {
                    icon: "settings"
                    label: qsTr("Settings")
                    current: root.page === "settings"
                    onClicked: root.openPage("settings")
                }
            }

            // This machine's own fingerprint, always visible: it is what a
            // user reads out when someone asks them to confirm identity.
            Column {
                id: identity
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 20
                anchors.bottomMargin: 18
                spacing: 4

                SectionLabel { size: 9; text: qsTr("This device") }

                Text {
                    text: Backend.shortFingerprint(Backend.fingerprint)
                    color: Theme.faint
                    font.family: Theme.fontMono
                    font.pixelSize: 10
                    width: parent.width
                    elide: Text.ElideRight
                }
            }
        }

        // ---- Content -----------------------------------------------------
        Item {
            anchors.left: sidebar.right
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.gutter
            anchors.rightMargin: Theme.gutter
            anchors.topMargin: 14
            anchors.bottomMargin: 18

            TitleBar {
                id: titleBar
                width: parent.width
                window: root
                title: root.page === "pair" ? qsTr("Pair a device")
                     : root.page === "activity" ? qsTr("Activity")
                     : root.page === "settings" ? qsTr("Settings")
                     : ""
                subtitle: Backend.statusMessage
            }

            Item {
                anchors.top: titleBar.bottom
                anchors.topMargin: root.page === "device" ? -6 : 8
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom

                // One page for whichever device is selected. It is not
                // rebuilt when the device's reading changes — only its
                // bindings move — so what is open on it (a folder being
                // browsed, a tab) stays open.
                DeviceView {
                    anchors.fill: parent
                    visible: root.page === "device" && root.selected !== null
                    device: root.selected
                    onPickFiles: (deviceId) => root.pickFiles(deviceId)
                    onPickFolder: (deviceId) => root.pickFolder(deviceId)
                    onSendTextRequested: (deviceId, name) => sendText.show(deviceId, name)
                    onDropped: (deviceId, urls) => root.sendUrls(deviceId, urls)
                }
                PairView {
                    anchors.fill: parent
                    visible: root.page === "pair"
                    onOpenDevice: (deviceId) => root.openDevice(deviceId)
                }
                ActivityView { anchors.fill: parent; visible: root.page === "activity" }
                SettingsView { anchors.fill: parent; visible: root.page === "settings" }
            }
        }
    }

    // Resize grip, since there is no decoration to drag.
    Item {
        width: 18
        height: 18
        anchors.right: parent.right
        anchors.bottom: parent.bottom

        HoverHandler { cursorShape: Qt.SizeFDiagCursor }
        DragHandler {
            target: null
            onActiveChanged: if (active) root.startSystemResize(Qt.BottomEdge | Qt.RightEdge)
        }
    }

    // While a phone controls this computer, it says so — on top of every
    // page, for as long as it lasts, with a way to end it. KWin shows its
    // own indicator too; this one names the phone.
    Rectangle {
        id: controlBanner
        visible: Backend.remoteController !== ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 20
        width: Math.min(parent.width - 60, bannerRow.implicitWidth + 36)
        height: 50
        radius: 25
        color: "#1A1408"
        border.width: 1
        border.color: Theme.warn
        z: 50

        Row {
            id: bannerRow
            anchors.centerIn: parent
            spacing: 12

            MazeIcon {
                name: "phone"
                color: Theme.warn
                width: 18
                height: 18
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: Backend.remoteControlMode === "full"
                      ? qsTr("%1 is controlling the mouse and keyboard").arg(Backend.nameOf(Backend.remoteController))
                      : qsTr("%1 is presenting — slide keys only").arg(Backend.nameOf(Backend.remoteController))
                color: Theme.text
                font.family: Theme.fontSans
                font.pixelSize: 13
            }
            MazeButton {
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Stop")
                destructive: true
                onClicked: Backend.stopRemoteControl()
            }
        }
    }

    ControlRequestOverlay {}
    PairingOverlay {}
    FileOfferOverlay { id: fileOffer }
    SendTextOverlay { id: sendText }

    Connections {
        target: Backend
        function onFileOffered(deviceId, transferId, filename, sizeBytes) {
            fileOffer.show(deviceId, transferId, filename, sizeBytes)
        }
    }
}
