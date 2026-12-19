pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * How a device is doing.
 *
 * Phones: battery, storage, memory, network, sound and the modes that
 * explain why it did not ring. Another computer: the system reading it
 * shares. A KDE Connect device: what its plugins report.
 *
 * Every value comes from the core, already validated field by field. A field
 * that did not survive is absent and its tile is left out rather than drawn
 * as zero — an empty reading and a reading of zero must not look alike. A
 * device out of reach keeps its last reading, labelled with its age, because
 * "82 % three minutes ago" still answers the question.
 */
Flickable {
    id: root

    /// The DeviceView this sits in.
    property var view: null

    readonly property var record: view ? view.record : ({})
    readonly property var status: record.status || ({})
    readonly property bool hasReading: Object.keys(status).length > 0

    contentHeight: column.implicitHeight + 10
    clip: true
    boundsBehavior: Flickable.StopAtBounds

    function bytes(value) {
        if (value === undefined) return ""
        const gib = value / (1024 * 1024 * 1024)
        if (gib >= 100) return qsTr("%1 GB").arg(Math.round(gib))
        if (gib >= 1) return qsTr("%1 GB").arg(gib.toFixed(1))
        return qsTr("%1 MB").arg(Math.round(value / (1024 * 1024)))
    }

    function usedPercent(free, total) {
        if (free === undefined || total === undefined || total <= 0) return -1
        return Math.round((1 - free / total) * 100)
    }

    function age(ms) {
        if (!ms) return ""
        const seconds = Math.max(0, Math.round(((root.view ? root.view.now : Date.now()) - ms) / 1000))
        if (seconds < 5) return qsTr("just now")
        if (seconds < 60) return qsTr("%1 s ago").arg(seconds)
        const minutes = Math.round(seconds / 60)
        if (minutes < 60) return qsTr("%1 min ago").arg(minutes)
        const hours = Math.round(minutes / 60)
        if (hours < 48) return qsTr("%1 h ago").arg(hours)
        return qsTr("%1 days ago").arg(Math.round(hours / 24))
    }

    /// The facts about a phone, as tiles: { icon, label, value, tone }.
    readonly property var phoneTiles: {
        const s = status
        const out = []
        if (s.batteryLevel !== undefined) {
            let how = qsTr("On battery")
            if (s.charging) {
                const plug = { ac: qsTr("wall charger"), usb: qsTr("USB"),
                               wireless: qsTr("wireless"), dock: qsTr("dock") }[s.plug]
                how = plug ? qsTr("Charging · %1").arg(plug) : qsTr("Charging")
            }
            if (s.batteryTemp !== undefined)
                how += "  ·  " + qsTr("%1 °C").arg(s.batteryTemp.toFixed(1))
            out.push({ icon: "bolt", label: qsTr("Battery"), value: qsTr("%1%").arg(s.batteryLevel),
                       detail: how,
                       tone: s.batteryLevel <= 15 && !s.charging ? 0 : s.charging ? 1 : -1 })
        }
        if (s.network !== undefined) {
            const net = { wifi: [ "wifi", qsTr("Wi-Fi") ], cellular: [ "cellular", qsTr("Mobile data") ],
                          ethernet: [ "ethernet", qsTr("Ethernet") ], vpn: [ "link", qsTr("VPN") ],
                          none: [ "offline", qsTr("Offline") ] }[s.network]
            if (net) {
                let detail = ""
                if (s.network === "wifi" && s.signal !== undefined)
                    detail = qsTr("Signal %1/4").arg(s.signal)
                if (s.metered === true && s.network !== "cellular")
                    detail = (detail !== "" ? detail + "  ·  " : "") + qsTr("Metered")
                out.push({ icon: net[0], label: qsTr("Network"), value: net[1], detail: detail,
                           tone: s.network === "none" ? 0
                               : s.network === "cellular" || (s.signal !== undefined && s.signal <= 1) ? 2 : 1 })
            }
        }
        if (s.ringer !== undefined) {
            const ring = { silent: [ "bellOff", qsTr("Silent"), 2 ], vibrate: [ "vibrate", qsTr("Vibrate"), -1 ],
                           normal: [ "bell", qsTr("Sound on"), -1 ] }[s.ringer]
            if (ring) {
                const modes = []
                if (s.dnd === true) modes.push(qsTr("Do not disturb"))
                if (s.powerSave === true) modes.push(qsTr("Power saver"))
                out.push({ icon: s.dnd === true ? "moon" : ring[0], label: qsTr("Sound"),
                           value: ring[1], detail: modes.join("  ·  "),
                           tone: s.dnd === true ? 2 : ring[2] })
            }
        }
        if (s.batteryHealth && s.batteryHealth !== "good" && s.batteryHealth !== "unknown") {
            const health = { overheat: qsTr("Battery overheating"), dead: qsTr("Battery dead"),
                             cold: qsTr("Battery too cold"), overvoltage: qsTr("Battery overvoltage"),
                             failure: qsTr("Battery failure") }[s.batteryHealth]
            if (health)
                out.push({ icon: "bolt", label: qsTr("Battery health"), value: health, detail: "", tone: 0 })
        }
        return out
    }

    /// A KDE Connect device: what its plugins send.
    readonly property var kdeTiles: {
        const d = record
        const out = []
        if (d.battery !== undefined && d.battery >= 0)
            out.push({ icon: "bolt", label: qsTr("Battery"), value: qsTr("%1%").arg(d.battery),
                       detail: d.charging ? qsTr("Charging") : qsTr("On battery"),
                       tone: d.battery <= 15 && !d.charging ? 0 : d.charging ? 1 : -1 })
        if (d.networkType !== undefined && d.networkType !== "")
            out.push({ icon: "cellular", label: qsTr("Mobile network"), value: d.networkType,
                       detail: d.networkStrength !== undefined && d.networkStrength >= 0
                               ? qsTr("Signal %1/4").arg(d.networkStrength) : "",
                       tone: -1 })
        return out
    }

    readonly property var tiles: view && view.isKde ? kdeTiles : view && view.isPhone ? phoneTiles : []

    Column {
        id: column
        width: root.width
        spacing: 14

        // ---- Fact tiles ------------------------------------------------
        Grid {
            id: grid
            width: parent.width
            visible: root.tiles.length > 0
            columns: Math.max(1, Math.min(root.tiles.length, width > 720 ? 4 : 2))
            columnSpacing: 10
            rowSpacing: 10
            readonly property real tileWidth: (width - columnSpacing * (columns - 1)) / columns

            Repeater {
                model: root.tiles

                Rectangle {
                    id: tile
                    required property var modelData
                    readonly property color toneColor: modelData.tone === 1 ? Theme.ok
                                                     : modelData.tone === 0 ? Theme.bad
                                                     : modelData.tone === 2 ? Theme.warn
                                                     : Theme.dim
                    width: grid.tileWidth
                    height: 96
                    radius: 14
                    color: Theme.pill
                    border.width: 1
                    border.color: Theme.hairline
                    opacity: root.view && root.view.connected ? 1 : 0.6

                    Row {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.leftMargin: 16
                        anchors.topMargin: 14
                        spacing: 7
                        MazeIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            width: 14
                            height: 14
                            name: tile.modelData.icon
                            color: tile.toneColor
                        }
                        SectionLabel {
                            anchors.verticalCenter: parent.verticalCenter
                            size: 9
                            text: tile.modelData.label
                        }
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 16
                        anchors.rightMargin: 12
                        anchors.top: parent.top
                        anchors.topMargin: 36
                        textFormat: Text.PlainText
                        text: tile.modelData.value
                        color: Theme.text
                        font.family: Theme.fontSans
                        font.pixelSize: 19
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 16
                        anchors.rightMargin: 12
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 13
                        text: tile.modelData.detail
                        color: Theme.dim
                        font.family: Theme.fontMono
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // ---- Storage and memory -----------------------------------------
        Rectangle {
            width: parent.width
            visible: root.view !== null && root.view.isPhone
                     && (root.status.storageTotal !== undefined || root.status.memoryTotal !== undefined)
            height: meters.implicitHeight + 32
            radius: 14
            color: Theme.pill
            border.width: 1
            border.color: Theme.hairline
            opacity: root.view && root.view.connected ? 1 : 0.6

            Row {
                id: meters
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 18
                anchors.rightMargin: 18
                spacing: 28
                readonly property real half: (width - spacing) / 2

                Meter {
                    width: meters.half
                    visible: root.status.storageTotal !== undefined
                    label: qsTr("Storage")
                    percent: Math.max(0, root.usedPercent(root.status.storageFree, root.status.storageTotal))
                    detail: qsTr("%1 free of %2").arg(root.bytes(root.status.storageFree))
                                                 .arg(root.bytes(root.status.storageTotal))
                }
                Meter {
                    width: meters.half
                    visible: root.status.memoryTotal !== undefined
                    label: qsTr("Memory")
                    percent: Math.max(0, root.usedPercent(root.status.memoryAvailable, root.status.memoryTotal))
                    detail: qsTr("%1 free of %2").arg(root.bytes(root.status.memoryAvailable))
                                                 .arg(root.bytes(root.status.memoryTotal))
                }
            }
        }

        // ---- Another computer's system reading ---------------------------
        Rectangle {
            readonly property var metrics: root.status.metrics || []
            width: parent.width
            visible: root.view !== null && root.view.isComputer && metrics.length > 0
            height: metricGrid.implicitHeight + 34
            radius: 14
            color: Theme.pill
            border.width: 1
            border.color: Theme.hairline
            opacity: root.view && root.view.connected ? 1 : 0.6

            Grid {
                id: metricGrid
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 18
                anchors.rightMargin: 18
                columns: 3
                columnSpacing: 24
                rowSpacing: 16
                Repeater {
                    model: (root.status.metrics || []).slice(0, 9)
                    delegate: Meter {
                        required property var modelData
                        width: (metricGrid.width - metricGrid.columnSpacing * 2) / 3
                        label: modelData.label
                        percent: modelData.percent
                        detail: modelData.detail
                    }
                }
            }
        }

        Flow {
            width: parent.width
            spacing: 8
            visible: root.view !== null && root.view.isComputer && (root.status.facts || []).length > 0
            Repeater {
                model: (root.status.facts || []).slice(0, 10)
                delegate: Chip {
                    required property var modelData
                    text: modelData
                }
            }
        }

        // ---- Why there is nothing to show -------------------------------
        // A device with sharing switched off and one that has not answered
        // yet look the same without it.
        Rectangle {
            width: parent.width
            visible: whyText.text !== ""
            height: whyText.implicitHeight + 30
            radius: 14
            color: "transparent"
            border.width: 1
            border.color: Theme.hairline

            Text {
                id: whyText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 18
                anchors.rightMargin: 18
                wrapMode: Text.WordWrap
                lineHeight: 1.4
                textFormat: Text.PlainText
                font.family: Theme.fontSans
                font.pixelSize: 12
                color: root.record.error ? Theme.warn : Theme.dim
                text: {
                    const v = root.view
                    if (!v || v.device === null)
                        return ""
                    if (v.isKde)
                        return root.tiles.length > 0 ? ""
                             : !v.connected ? qsTr("Not reachable. Open the KDE Connect app on the phone, on the same network.")
                             : qsTr("KDE Connect sends the battery and the mobile network when those plugins are on for this device.")
                    if (v.isComputer) {
                        if (!v.connected)
                            return qsTr("Not reachable")
                        if (root.record.canStatus !== true)
                            return qsTr("%1 does not share its system reading with this computer. Turn on “System status” for this computer there.").arg(v.name)
                        return root.record.error || ""
                    }
                    if (root.hasReading)
                        return ""
                    return root.record.error ? root.record.error
                         : !v.connected ? qsTr("Not reachable. Open Maze Connect on the phone, on the same network.")
                         : root.record.canStatus !== true ? qsTr("This phone's Maze Connect does not share its status yet — update it to 0.15.0 or later.")
                         : qsTr("Asking the phone…")
                }
            }
        }

        // ---- Freshness ----------------------------------------------------
        Item {
            width: parent.width
            height: refresh.height
            visible: root.view !== null && !root.view.isKde

            Text {
                anchors.left: parent.left
                anchors.right: refresh.left
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                text: {
                    if (root.record.ringNotice) return root.record.ringNotice
                    if (!root.record.updatedMs)
                        return root.view && root.view.connected ? qsTr("Waiting for a reading") : ""
                    const when = qsTr("Updated %1").arg(root.age(root.record.updatedMs))
                    return root.hasReading && root.record.error && root.view.isPhone
                           ? when + "  ·  " + root.record.error : when
                }
                color: root.record.ringNotice ? Theme.warn : Theme.faint
                font.family: Theme.fontMono
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            MazeButton {
                id: refresh
                anchors.right: parent.right
                text: qsTr("Refresh")
                enabled: root.view !== null && root.view.connected
                onClicked: root.view.isComputer ? Backend.refreshComputer(root.view.deviceId)
                                                : Backend.refreshPhones()
            }
        }
    }
}
