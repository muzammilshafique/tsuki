import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Effects

// Matches AddGameDialog.qml & EpicDownloadDialog.qml pixel-for-pixel.
Popup {
    id: root
    objectName: "gogDownloadDialog"
    modal: true
    focus: true
    width: Math.min(parent ? parent.width - 48 : 580, 580)
    readonly property real maxBodyHeight: Math.max(200, (parent ? parent.height : 720) - 180)
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: parent ? Math.round((parent.height - height) / 2) : 0
    padding: 0
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0.0; to: 1.0; duration: 180; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.96; to: 1.0; duration: 180; easing.type: Easing.OutCubic }
    }
    exit: Transition {
        NumberAnimation { property: "opacity"; from: 1.0; to: 0.0; duration: 140; easing.type: Easing.InCubic }
        NumberAnimation { property: "scale"; from: 1.0; to: 0.96; duration: 140; easing.type: Easing.InCubic }
    }

    property string gogGameId: ""
    property string gameTitle: ""
    property bool hasLinuxBuild: false
    property bool hasWindowsBuild: true
    property string linuxSizeFormatted: ""
    property string windowsSizeFormatted: ""
    property string platform: "windows"
    property string installDir: ""
    property int runnerIndex: 0
    property bool useDedicatedPrefix: false
    property int existingPrefixIndex: 0
    property string customPrefixName: ""
    property string customPrefixLocation: appSettings ? appSettings.defaultPrefixLocation : ""
    property string prefixArch: "win64"

    signal downloadStarted(string gameId)

    function openForGame(gameId, data) {
        const d = data || ({})
        root.gogGameId = gameId || ""
        root.gameTitle = d.title || "Game"
        root.hasLinuxBuild = Boolean(d.hasLinuxBuild)
        root.hasWindowsBuild = Boolean(d.hasWindowsBuild)
        root.linuxSizeFormatted = d.linuxSizeFormatted || ""
        root.windowsSizeFormatted = d.windowsSizeFormatted || ""
        root.platform = root.hasLinuxBuild ? "linux" : "windows"
        root.installDir = (appSettings && appSettings.defaultGogInstallLocation)
            ? appSettings.defaultGogInstallLocation
            : ""
        root.runnerIndex = 0
        root.useDedicatedPrefix = false
        root.existingPrefixIndex = 0
        const pfxs = (uiController && uiController.prefixManager && uiController.prefixManager.prefixes)
            ? uiController.prefixManager.prefixes : []
        for (let i = 0; i < pfxs.length; ++i) {
            if (pfxs[i].id === "default-prefix") { root.existingPrefixIndex = i; break }
        }
        root.customPrefixName = (uiController && uiController.prefixManager)
            ? uiController.prefixManager.suggestShortPrefixName(root.gameTitle) : ""
        root.customPrefixLocation = appSettings ? appSettings.defaultPrefixLocation : ""
        root.prefixArch = "win64"
        root.open()
        Qt.callLater(function() { submitBtn.forceActiveFocus() })
    }

    function submitInstall() {
        const gogSvc = uiController ? uiController.gogService : null
        if (!gogSvc || root.gogGameId.length === 0) return
        const base = installDirField.text.trim()
        const safeFolder = gogSvc.sanitizeDirName(root.gameTitle, "GOG_" + root.gogGameId)
        const fullDir = base.length > 0 ? (base + "/" + safeFolder) : ""
        let chosenRunnerId = ""
        let pfxMode = "default-prefix"
        if (root.platform === "windows") {
            const runners = (uiController && uiController.runnerManager) ? uiController.runnerManager.installedRunners : []
            if (root.runnerIndex > 0 && root.runnerIndex - 1 < runners.length) {
                chosenRunnerId = runners[root.runnerIndex - 1].id
            }
            if (root.useDedicatedPrefix) {
                pfxMode = "dedicated"
            } else {
                const pfxs = (uiController && uiController.prefixManager) ? uiController.prefixManager.prefixes : []
                if (root.existingPrefixIndex >= 0 && root.existingPrefixIndex < pfxs.length) {
                    pfxMode = pfxs[root.existingPrefixIndex].id
                }
            }
        }
        gogSvc.installGame(
            root.gogGameId,
            root.platform,
            fullDir,
            chosenRunnerId,
            pfxMode,
            root.customPrefixName,
            root.customPrefixLocation,
            root.prefixArch
        )
        root.downloadStarted(root.gogGameId)
        root.close()
    }

    readonly property var runnerOptions: {
        let opts = ["Global Default"]
        const list = (uiController && uiController.runnerManager && uiController.runnerManager.installedRunners)
            ? uiController.runnerManager.installedRunners : []
        for (let i = 0; i < list.length; ++i) opts.push(list[i].name)
        return opts
    }

    readonly property var prefixOptions: {
        let opts = []
        const list = (uiController && uiController.prefixManager && uiController.prefixManager.prefixes)
            ? uiController.prefixManager.prefixes : []
        for (let i = 0; i < list.length; ++i) opts.push(list[i].name)
        return opts
    }

    background: Rectangle {
        color: appSettings.surfaceColor
        radius: 12
        border.color: appSettings.isEffectiveDark ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0, 0, 0, 0.10)
        border.width: 1
        layer.enabled: root.visible
        layer.effect: MultiEffect {
            shadowEnabled: true
            shadowColor: Qt.rgba(0, 0, 0, appSettings.isEffectiveDark ? 0.60 : 0.22)
            shadowBlur: 0.75
            shadowVerticalOffset: 8
        }
    }

    contentItem: ColumnLayout {
        focus: true
        spacing: 0
        Keys.onEscapePressed: (event) => { event.accepted = true; root.close() }
        Keys.onBackPressed: (event) => { event.accepted = true; root.close() }

        // ── Compact Header (Matches AddGameDialog.qml) ───────────────────────
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 54

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 16
                spacing: 10

                YIcon {
                    size: 20
                    symbol: root.platform === "linux" ? "terminal" : "desktop_windows"
                    color: appSettings.accentColor
                }

                Label {
                    Layout.fillWidth: true
                    text: "Install " + root.gameTitle
                    color: appSettings.textColor
                    font.family: "Rubik"
                    font.pixelSize: 17
                    font.weight: Font.Bold
                    font.letterSpacing: -0.2
                    elide: Text.ElideRight
                }

                Rectangle {
                    height: 20
                    radius: 6
                    implicitWidth: badgeLbl.implicitWidth + 14
                    color: appSettings.secondaryContainer
                    Label {
                        id: badgeLbl
                        anchors.centerIn: parent
                        text: root.platform === "linux" ? "Native" : "Wine · Proton"
                        color: appSettings.onSecondaryContainer
                        font.family: "JetBrains Mono NF"
                        font.pixelSize: 11
                        font.weight: Font.Medium
                    }
                }

                Item {
                    width: 32; height: 32
                    Rectangle {
                        anchors.fill: parent
                        radius: 8
                        color: appSettings.surfaceContainerHighest
                        opacity: closeHover.hovered ? 1.0 : 0.0
                    }
                    YIcon { anchors.centerIn: parent; size: 16; symbol: "close"; color: appSettings.textSecColor }
                    HoverHandler { id: closeHover; cursorShape: Qt.PointingHandCursor }
                    MouseArea { anchors.fill: parent; onClicked: root.close() }
                }
            }

            Rectangle {
                anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                height: 1; color: appSettings.borderColor
            }
        }

        // ── Scrollable Body ──────────────────────────────────────────────────
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(bodyCol.implicitHeight + 32, root.maxBodyHeight)
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: bodyCol
                width: root.width - 40
                x: 20
                y: 16
                spacing: 14

                // Platform Selector (when both Linux & Windows exist)
                ColumnLayout {
                    visible: root.hasLinuxBuild && root.hasWindowsBuild
                    Layout.fillWidth: true
                    spacing: 6
                    Label { text: "Platform"; color: appSettings.textSecColor; font.pixelSize: 12; font.weight: Font.Medium }
                    M3PillGroup {
                        Layout.fillWidth: true
                        model: [
                            { label: root.linuxSizeFormatted ? ("Linux · " + root.linuxSizeFormatted) : "Linux", val: "linux" },
                            { label: root.windowsSizeFormatted ? ("Windows · " + root.windowsSizeFormatted) : "Windows", val: "windows" }
                        ]
                        selectedValue: root.platform
                        onSelectionChanged: (val) => { root.platform = String(val) }
                    }
                }

                // Install Directory
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Label { text: "Install Location"; color: appSettings.textSecColor; font.pixelSize: 12; font.weight: Font.Medium }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        M3TextField {
                            id: installDirField
                            Layout.fillWidth: true
                            text: root.installDir
                            placeholderText: "~/Games/GOG"
                            onTextChanged: root.installDir = text
                        }
                        M3Button {
                            text: "Browse"
                            iconSymbol: "folder_open"
                            buttonType: "tonal"
                            onClicked: {
                                const picked = uiController.selectFolder("Select GOG Install Location", root.installDir)
                                if (picked && picked.length > 0) root.installDir = picked
                            }
                        }
                    }
                }

                // Native Linux hint
                Label {
                    visible: root.platform === "linux"
                    Layout.fillWidth: true
                    text: "Runs natively on Linux without Proton or a Wine prefix."
                    color: appSettings.textSecColor
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }

                // Windows Runner & Prefix (exact AddGameDialog structure)
                ColumnLayout {
                    visible: root.platform === "windows"
                    Layout.fillWidth: true
                    spacing: 14

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Label { text: "Runner"; color: appSettings.textSecColor; font.pixelSize: 12; font.weight: Font.Medium }
                        StyledCombo {
                            Layout.fillWidth: true
                            comboModel: root.runnerOptions
                            selectedIndex: root.runnerIndex
                            onSelected: (idx) => { root.runnerIndex = idx }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Label { text: "Wine Prefix"; color: appSettings.textSecColor; font.pixelSize: 12; font.weight: Font.Medium }
                        M3PillGroup {
                            Layout.fillWidth: true
                            model: [
                                { label: "Existing", val: false },
                                { label: "Dedicated", val: true }
                            ]
                            selectedValue: root.useDedicatedPrefix
                            onSelectionChanged: (val) => { root.useDedicatedPrefix = Boolean(val) }
                        }
                    }

                    StyledCombo {
                        visible: !root.useDedicatedPrefix
                        Layout.fillWidth: true
                        comboModel: root.prefixOptions
                        selectedIndex: root.existingPrefixIndex
                        onSelected: (idx) => { root.existingPrefixIndex = idx }
                    }

                    ColumnLayout {
                        visible: root.useDedicatedPrefix
                        Layout.fillWidth: true
                        spacing: 8
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            M3TextField {
                                Layout.fillWidth: true
                                text: root.customPrefixName
                                placeholderText: "Prefix name"
                                onTextChanged: root.customPrefixName = text
                            }
                            M3PillGroup {
                                model: [
                                    { label: "64-bit", val: "win64" },
                                    { label: "32-bit", val: "win32" }
                                ]
                                selectedValue: root.prefixArch
                                onSelectionChanged: (val) => { root.prefixArch = String(val) }
                            }
                        }
                        M3TextField {
                            Layout.fillWidth: true
                            text: root.customPrefixLocation
                            placeholderText: "Prefix directory"
                            onTextChanged: root.customPrefixLocation = text
                        }
                    }
                }

                Item { height: 4 }
            }
        }

        // ── Footer (Matches AddGameDialog.qml) ───────────────────────────────
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 62
            color: appSettings.surfaceContainerLow
            radius: 12

            Rectangle {
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                height: 1; color: appSettings.borderColor
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 20
                spacing: 10

                Label {
                    visible: root.platform === "linux" ? root.linuxSizeFormatted.length > 0 : root.windowsSizeFormatted.length > 0
                    text: root.platform === "linux" ? root.linuxSizeFormatted : root.windowsSizeFormatted
                    color: appSettings.textSecColor
                    font.pixelSize: 12
                }

                Item { Layout.fillWidth: true }

                M3Button {
                    text: "Cancel"
                    buttonType: "tonal"
                    onClicked: root.close()
                }

                M3Button {
                    id: submitBtn
                    text: "Download"
                    iconSymbol: "download"
                    buttonType: "filled"
                    onClicked: root.submitInstall()
                }
            }
        }
    }
}
