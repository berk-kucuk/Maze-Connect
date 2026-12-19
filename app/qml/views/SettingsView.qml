pragma ComponentBehavior: Bound

import QtQuick
import MazeConnect.App

/**
 * The app's own settings — what applies to every device.
 *
 * What one device may do here (control the mouse, unlock the screen, lock it
 * when it leaves, send files without asking) is on that device's page, under
 * Permissions. This page keeps the rest: this computer's identity and
 * startup, the commands it offers, sudo and polkit, and KDE Connect.
 */
Item {
    id: root

    property string tab: "general"

    // KDE Connect may have been installed in a terminal meanwhile.
    onVisibleChanged: if (visible) {
        Backend.refreshKdeConnect()
        Backend.refreshAdminApproval()
    }

    TabStrip {
        id: tabs
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        current: root.tab
        model: [
            { key: "general", label: qsTr("General") },
            { key: "commands", label: qsTr("Commands"), badge: 0 },
            { key: "admin", label: qsTr("sudo and administrator prompts") },
            { key: "kde", label: qsTr("KDE Connect") }
        ]
        onPicked: (key) => root.tab = key
    }

    component Section: Flickable {
        default property alias content: inner.data
        anchors.fill: parent
        contentHeight: inner.implicitHeight + 10
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: inner
            width: parent.width
            spacing: 10
        }
    }

    component CommandBox: Rectangle {
        id: box
        property string intro: ""
        property string commands: ""
        visible: commands !== ""
        width: parent ? parent.width : 400
        height: boxColumn.implicitHeight + 26
        radius: 14
        color: "#0B0B0E"
        border.width: 1
        border.color: Theme.hairline

        Column {
            id: boxColumn
            anchors.left: parent.left
            anchors.right: copy.left
            anchors.leftMargin: 18
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: box.intro
                color: Theme.faint
                font.family: Theme.fontSans
                font.pixelSize: 11
            }
            Text {
                width: parent.width
                text: box.commands
                textFormat: Text.PlainText
                color: Theme.text
                font.family: Theme.fontMono
                font.pixelSize: 11
                lineHeight: 1.5
                wrapMode: Text.WrapAnywhere
            }
        }
        MazeButton {
            id: copy
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Copy")
            onClicked: Backend.copyText(box.commands)
        }
    }

    Item {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: tabs.bottom
        anchors.topMargin: 16
        anchors.bottom: parent.bottom

        // ---- General -------------------------------------------------------
        Section {
            visible: root.tab === "general"

            SectionLabel { text: qsTr("This device") }

            Pill { label: qsTr("Name"); value: Backend.deviceName }
            Pill {
                // Full grouped fingerprint: this is what a user reads out
                // when someone asks them to confirm which machine they are.
                label: qsTr("Fingerprint")
                value: Backend.shortFingerprint(Backend.fingerprint)
            }
            Pill {
                label: qsTr("Address")
                value: Backend.listenAddress
                state_: Backend.listenAddress === "" ? 0 : 1
                showDot: true
            }
            Pill {
                label: qsTr("Received files")
                value: Backend.inboxPath
                interactive: true
                onClicked: Backend.openInbox()
            }

            Item { width: 1; height: 10 }
            SectionLabel { text: qsTr("Startup") }

            SettingRow {
                icon: "bolt"
                title: qsTr("Start with my session")
                description: Backend.autostartEnabled
                      ? qsTr("Maze Connect starts with your session and waits in the tray. Closing the window leaves your phone connected — only Quit, from the tray menu, ends the link.")
                      : qsTr("Maze Connect only runs when you open it. Your phone cannot reach this computer while it is closed.")
                control: Toggle {
                    checked: Backend.autostartEnabled
                    onToggled: Backend.autostartEnabled = !Backend.autostartEnabled
                }
            }

            Item { width: 1; height: 10 }
            SectionLabel { text: qsTr("Sharing with every device") }

            SettingRow {
                icon: "clipboard"
                title: qsTr("Clipboard sync")
                description: qsTr("What you copy here goes to linked phones that also have sync on, and what they copy lands here. Passwords copied from a password manager are never sent. A phone can only send its clipboard while Maze Connect is open on it — Android allows nothing else.")
                control: Toggle {
                    checked: Backend.clipboardSync
                    onToggled: Backend.clipboardSync = !Backend.clipboardSync
                }
            }

            SettingRow {
                icon: "folder"
                title: qsTr("Shared folder")
                description: qsTr("Linked phones can browse and download from this one folder — nothing outside it, no hidden files, no links out of it. Put in it what you want on your phone.")
                control: MazeButton {
                    text: qsTr("Open")
                    onClicked: Backend.openSharedFolder()
                }
                extra: Text {
                    width: parent ? parent.width : 300
                    text: Backend.sharedFolderPath
                    color: Theme.text
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                }
            }

            Item { width: 1; height: 10 }
            SectionLabel { text: qsTr("Language") }

            LanguagePicker { width: parent.width }

            Item { width: 1; height: 10 }
            SectionLabel { text: qsTr("Security") }

            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("A paired phone can use every capability. The boundary is pairing itself: nothing reaches this computer until you have confirmed the six digits on both screens. Commands are the exception in the other direction — only the entries in your allow-list can ever run, and nothing the phone sends is passed to a shell.")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 12
                lineHeight: 1.45
                bottomPadding: 4
            }
            Pill {
                label: qsTr("Transport")
                value: qsTr("TLS 1.3, mutual")
                state_: 1
                showDot: true
            }
            Pill {
                label: qsTr("Peer authentication")
                value: qsTr("Pinned public key")
                state_: 1
                showDot: true
            }
            Pill {
                label: qsTr("Paired devices")
                value: Backend.pairedCount
            }

            Text {
                width: parent.width
                topPadding: 18
                horizontalAlignment: Text.AlignHCenter
                text: qsTr("Maze Connect %1 · for Maze Linux").arg(Qt.application.version)
                color: Theme.faint
                font.family: Theme.fontMono
                font.pixelSize: 10
            }
        }

        // ---- Commands ------------------------------------------------------
        // The allow-list this computer offers its devices. Its own page, as
        // before: the file is the security boundary and is read in full here.
        CommandsView {
            anchors.fill: parent
            visible: root.tab === "commands"
        }

        // ---- sudo and polkit -------------------------------------------------
        // Root's to set up, so this shows where it stands and the exact
        // commands for what is left — nothing here changes it.
        Section {
            id: admin
            visible: root.tab === "admin"

            readonly property var st: Backend.adminApproval
            readonly property var enrolled: st.enrolled || []

            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("sudo and polkit (Partition Manager, Discover, run0…) can ask the phone first. The prompt shows a two-digit code; type it on the phone and touch the sensor. No phone, no answer, or an SSH session — the password is asked as before.")
                color: Theme.dim
                font.family: Theme.fontSans
                font.pixelSize: 12
                lineHeight: 1.45
                bottomPadding: 6
            }

            Pill {
                label: qsTr("PAM module")
                value: admin.st.moduleInstalled ? qsTr("Installed") : qsTr("Not installed")
                showDot: true
                state_: admin.st.moduleInstalled ? 1 : 0
            }
            Pill {
                label: qsTr("Phones enrolled by root")
                detail: admin.enrolled.join("   ")
                value: admin.enrolled.length === 0 ? qsTr("None")
                     : admin.enrolled.length === 1 ? qsTr("1 phone")
                     : qsTr("%1 phones").arg(admin.enrolled.length)
                showDot: true
                state_: admin.enrolled.length > 0 ? 1 : -1
            }
            Pill {
                label: qsTr("sudo")
                value: admin.st.sudoEnabled ? qsTr("Asks the phone") : qsTr("Password only")
                showDot: true
                state_: admin.st.sudoEnabled ? 1 : -1
            }
            Pill {
                label: qsTr("polkit / run0")
                value: admin.st.polkitEnabled ? qsTr("Asks the phone") : qsTr("Password only")
                showDot: true
                state_: admin.st.polkitEnabled ? 1 : -1
            }
            Pill {
                visible: (admin.st.relayError || "") !== ""
                label: qsTr("Approval relay")
                detail: admin.st.relayError || ""
                value: qsTr("Not running")
                showDot: true
                state_: 0
                trailing: MazeButton {
                    text: qsTr("Retry")
                    onClicked: Backend.restartApprovalRelay()
                }
            }

            Item { width: 1; height: 4 }

            // What is left to do, as commands to paste — only the missing steps.
            CommandBox {
                intro: qsTr("Still to do, in a terminal:")
                commands: {
                    if (admin.st.moduleInstalled !== true)
                        return ""
                    const lines = []
                    if (admin.enrolled.length === 0)
                        lines.push("sudo maze-connect-approvers enroll")
                    if (!admin.st.sudoEnabled)
                        lines.push("sudo maze-connect-approvers pam enable sudo")
                    if (!admin.st.polkitEnabled)
                        lines.push("sudo maze-connect-approvers pam enable polkit")
                    return lines.join("\n")
                }
            }

            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                topPadding: 6
                text: qsTr("Which phone may unlock this screen and answer these prompts is set on each phone's page, under Permissions.")
                color: Theme.faint
                font.family: Theme.fontSans
                font.pixelSize: 12
            }
        }

        // ---- KDE Connect -----------------------------------------------------
        // The system's own kdeconnectd, switched from here. Not everyone wants
        // to sideload an APK, and an iPhone cannot run the Maze Connect app at
        // all — the KDE Connect app is in both stores.
        Section {
            id: kde
            visible: root.tab === "kde"

            readonly property var st: Backend.kdeConnect

            SettingRow {
                icon: "link"
                title: qsTr("KDE Connect compatibility")
                description: !kde.st.installed
                      ? qsTr("Lets the KDE Connect app — Android, iPhone, or another computer — work with this computer, without the Maze Connect app. KDE Connect is not installed yet; the command is below.")
                      : kde.st.enabled
                        ? qsTr("Devices with the KDE Connect app can pair with this computer too; they appear in the sidebar with your other devices. KDE Connect has its own pairing and its own permissions — Maze Connect's six-digit check, command allow-list and approvals do not apply to it. Set what it may do in KDE Connect's settings.")
                        : qsTr("Lets the KDE Connect app — Android, iPhone, or another computer — work with this computer, without the Maze Connect app. Off: KDE Connect is not running and does not start with your session.")
                control: Toggle {
                    enabled: kde.st.installed === true
                    checked: kde.st.enabled === true
                    onToggled: Backend.setKdeConnectEnabled(!checked)
                }
            }

            Pill {
                visible: kde.st.installed === true && kde.st.enabled === true
                label: qsTr("KDE Connect")
                value: kde.st.running ? qsTr("Running") : qsTr("Starting…")
                showDot: true
                state_: kde.st.running ? 1 : 0
                trailing: MazeButton {
                    text: qsTr("Settings")
                    onClicked: Backend.openKdeConnectSettings()
                }
            }

            // Installing is root's part: the command to paste. The firewall
            // needs nothing here — the package opened KDE Connect's ports.
            CommandBox {
                intro: qsTr("Install it, in a terminal:")
                commands: kde.st.installed ? "" : "sudo pacman -S kdeconnect"
            }
        }
    }
}
