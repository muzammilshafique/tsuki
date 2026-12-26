import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Effects
import "../components"

Page {
    id: root
    objectName: "storeGamePage"

    property string storeType: "epic" // "epic" or "gog"
    property string epicAppName: ""
    property string gogGameId: ""
    property bool externalModalOpen: false

    signal backRequested()

    readonly property bool isEpic: root.storeType === "epic"
    readonly property var epicSvc: uiController ? uiController.epicService : null
    readonly property var gogSvc: uiController ? uiController.gogService : null

    property var itemData: ({})
    property bool _didRequestEpicMeta: false
    property bool _didRequestEpicArtwork: false

    // Live download state
    property bool isDownloading: false
    property bool isPaused: false
    property double downloadProgress: 0
    property string downloadSpeedText: ""
    property string downloadEtaText: ""
    property string downloadedSizeText: ""
    property string totalDownloadSizeText: ""

    function refreshItemSnapshot() {
        if (root.isEpic && root.epicSvc && root.epicAppName.length > 0) {
            root.itemData = root.epicSvc.getEpicGameMap(root.epicAppName) || ({})
        } else if (!root.isEpic && root.gogSvc && root.gogGameId.length > 0) {
            root.itemData = root.gogSvc.getGameItem(root.gogGameId) || ({})
        }
    }

    function requestInitialMetaOnce() {
        if (!root.isEpic) {
            if (root.gogSvc && root.gogGameId.length > 0 && (!root.itemData.rawBannerPath || String(root.itemData.rawBannerPath).length === 0)) {
                if (typeof root.gogSvc.requestBannerArtwork === "function") {
                    root.gogSvc.requestBannerArtwork(root.gogGameId)
                }
            }
            return
        }
        if (!root.epicSvc || root.epicAppName.length === 0) return
        if (!root._didRequestEpicMeta) {
            root._didRequestEpicMeta = true
            if (typeof root.epicSvc.fetchInstallInfo === "function") {
                root.epicSvc.fetchInstallInfo(root.epicAppName)
            }
        }
        if (!root._didRequestEpicArtwork) {
            root._didRequestEpicArtwork = true
            if (typeof root.epicSvc.requestDetailArtwork === "function") {
                root.epicSvc.requestDetailArtwork(root.epicAppName)
            }
        }
    }

    function syncDownloadState() {
        let st = ({})
        if (root.isEpic && root.epicSvc && root.epicAppName.length > 0) {
            st = root.epicSvc.getDownloadState(root.epicAppName) || ({})
        } else if (!root.isEpic && root.gogSvc && root.gogGameId.length > 0) {
            st = root.gogSvc.getDownloadState(root.gogGameId) || ({})
        }
        root.isDownloading = Boolean(st.isDownloading)
        root.isPaused = Boolean(st.isPaused)
        root.downloadProgress = Number(st.progress || 0)
        root.downloadSpeedText = st.speedText || ""
        root.downloadEtaText = st.eta || ""
        root.downloadedSizeText = st.downloadedSizeStr || ""
        root.totalDownloadSizeText = st.totalSizeStr || ""
    }

    function isAnyModalOpen() {
        return root.externalModalOpen
            || Boolean(gogDownloadLoader.item && gogDownloadLoader.item.visible)
            || Boolean(epicDownloadLoader.item && epicDownloadLoader.item.visible)
            || Boolean(epicImportLoader.item && epicImportLoader.item.visible)
    }

    function isTextInputActive() {
        return false
    }

    function focusPrimaryAction() {
        if (root.isDownloading && pauseBtn.visible) pauseBtn.forceActiveFocus()
        else if (downloadBtn.visible) downloadBtn.forceActiveFocus()
        else backBtn.forceActiveFocus()
    }

    function openDownloadFlow() {
        if (root.isDownloading) return
        if (root.isEpic) {
            if (epicDownloadLoader.item) epicDownloadLoader.item.openForApp(root.epicAppName)
            else epicDownloadLoader.active = true
        } else {
            if (gogDownloadLoader.item) gogDownloadLoader.item.openForGame(root.gogGameId, root.itemData)
            else gogDownloadLoader.active = true
        }
    }

    readonly property url heroSource: {
        const b = root.itemData.bannerPath || root.itemData.bannerUrl || ""
        if (b && String(b).length > 0) return b
        const c = root.itemData.coverPath || root.itemData.coverUrl || ""
        return c || ""
    }
    readonly property string gameTitle: root.itemData.title || (root.isEpic ? root.epicAppName : "Game")
    readonly property string gameDescription: {
        let s = root.itemData.description || ""
        s = s.replace(/&nbsp;/g, " ").replace(/&amp;/g, "&").replace(/&quot;/g, "\"").replace(/&#39;/g, "'").replace(/&lt;/g, "<").replace(/&gt;/g, ">")
        return s.trim()
    }
    readonly property string developerText: root.itemData.developer || root.itemData.publisher || ""
    readonly property bool hasLinuxBuild: !root.isEpic && Boolean(root.itemData.hasLinuxBuild)
    readonly property bool hasWindowsBuild: root.isEpic || Boolean(root.itemData.hasWindowsBuild)
    readonly property string dlSizeText: {
        if (root.isEpic) return root.itemData.downloadSizeFormatted || ""
        if (root.hasLinuxBuild && root.itemData.linuxSizeFormatted) return root.itemData.linuxSizeFormatted
        return root.itemData.windowsSizeFormatted || ""
    }
    readonly property string installSizeText: {
        if (root.isEpic) return root.itemData.installSizeFormatted || ""
        return ""
    }
    readonly property string storeUrl: {
        if (!root.isEpic) return root.itemData.storeUrl || ""
        return "https://store.epicgames.com/en-US/browse?q=" + encodeURIComponent(root.gameTitle)
    }

    Component.onCompleted: {
        refreshItemSnapshot()
        syncDownloadState()
        requestInitialMetaOnce()
        Qt.callLater(focusPrimaryAction)
    }

    Keys.onEscapePressed: (event) => {
        event.accepted = true
        if (!isAnyModalOpen()) root.backRequested()
    }
    Keys.onBackPressed: (event) => {
        event.accepted = true
        if (!isAnyModalOpen()) root.backRequested()
    }
    Keys.onPressed: (event) => {
        if (!isAnyModalOpen() && event.key === Qt.Key_Backspace) {
            event.accepted = true
            root.backRequested()
        }
    }

    Connections {
        target: root.epicSvc
        enabled: root.isEpic
        function onInstallInfoReady(appName) {
            if (appName === root.epicAppName) root.refreshItemSnapshot()
        }
        function onLibraryUpdated() { root.refreshItemSnapshot() }
        function onDownloadStateChanged(appName) {
            if (appName === root.epicAppName) root.syncDownloadState()
        }
    }

    Connections {
        target: root.gogSvc
        enabled: !root.isEpic
        function onLibraryUpdated() { root.refreshItemSnapshot() }
        function onDownloadStateChanged(gid) {
            if (gid === root.gogGameId) root.syncDownloadState()
        }
    }

    background: Rectangle { color: appSettings.bgColor }

    // ── Hero Artwork Background (clean, full-height, theme-color bottom shadow only) ─
    Item {
        id: heroLayer
        anchors.fill: parent
        clip: true
        readonly property color baseBg: appSettings.bgColor

        Rectangle { anchors.fill: parent; color: heroLayer.baseBg }

        Image {
            id: heroImg
            anchors.fill: parent
            source: root.heroSource
            fillMode: Image.PreserveAspectCrop
            horizontalAlignment: Image.AlignHCenter
            verticalAlignment: Image.AlignTop
            asynchronous: true
            smooth: true
            opacity: status === Image.Ready ? 1.0 : 0.0
            Behavior on opacity { NumberAnimation { duration: 280; easing.type: Easing.OutCubic } }
        }

        // Theme-color shadow strictly behind bottom controls & overview
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: Math.round(parent.height * 0.44)
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(heroLayer.baseBg.r, heroLayer.baseBg.g, heroLayer.baseBg.b, 0.0) }
                GradientStop { position: 0.45; color: Qt.rgba(heroLayer.baseBg.r, heroLayer.baseBg.g, heroLayer.baseBg.b, 0.62) }
                GradientStop { position: 0.80; color: Qt.rgba(heroLayer.baseBg.r, heroLayer.baseBg.g, heroLayer.baseBg.b, 0.94) }
                GradientStop { position: 1.0; color: heroLayer.baseBg }
            }
        }
    }

    // ── Fixed Floating Expanding Back Button (matches GameDetailPage.qml) ────
    Button {
        id: backBtn
        font.pixelSize: 13
        font.weight: Font.DemiBold
        padding: 0
        activeFocusOnTab: false
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.topMargin: 24
        z: 100

        readonly property bool kbFocused: backBtn.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
        readonly property bool isBtnActive: backBtn.hovered || backBtn.kbFocused
        property real expandedWidth: 10 + 18 + 8 + backLabel.implicitWidth + 14
        implicitWidth: isBtnActive ? expandedWidth : 40
        implicitHeight: 40

        Behavior on implicitWidth {
            SpringAnimation { spring: 4; damping: 0.25; epsilon: 0.25 }
        }

        background: Rectangle {
            property color accent: appSettings.accentColor
            radius: 20
            color: backBtn.isBtnActive ? accent : appSettings.surfaceContainerHigh
            border.width: 0
            scale: backBtn.pressed ? 0.96 : (backBtn.kbFocused ? 1.02 : 1.0)
            Behavior on color { ColorAnimation { duration: 150 } }
            Behavior on scale { NumberAnimation { duration: 100 } }

            layer.enabled: backBtn.visible
            layer.effect: MultiEffect {
                shadowEnabled: true
                shadowColor: Qt.rgba(0, 0, 0, appSettings.isEffectiveDark ? 0.50 : 0.20)
                shadowBlur: 0.5
                shadowVerticalOffset: 2
            }
        }

        contentItem: Item {
            clip: true
            implicitWidth: backBtn.implicitWidth
            implicitHeight: 40

            Row {
                anchors.left: parent.left
                anchors.leftMargin: 9
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                spacing: 8

                Item {
                    width: 18
                    height: parent.height
                    YIcon {
                        anchors.centerIn: parent
                        size: 20
                        symbol: "arrow_back"
                        color: backBtn.isBtnActive ? appSettings.onPrimary : appSettings.accentColor
                    }
                }

                Label {
                    id: backLabel
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Back"
                    color: backBtn.isBtnActive ? appSettings.onPrimary : appSettings.accentColor
                    font: backBtn.font
                    renderType: Text.QtRendering
                    opacity: backBtn.isBtnActive ? 1.0 : 0.0
                    Behavior on opacity { NumberAnimation { duration: 150 } }
                }
            }
        }

        onClicked: root.backRequested()
        Keys.onDownPressed: (event) => { event.accepted = true; root.focusPrimaryAction() }
        Keys.onRightPressed: (event) => { event.accepted = true; root.focusPrimaryAction() }
        Keys.onReturnPressed: (event) => { event.accepted = true; root.backRequested() }
        Keys.onEnterPressed: (event) => { event.accepted = true; root.backRequested() }
        Keys.onSpacePressed: (event) => { event.accepted = true; root.backRequested() }
        Keys.onEscapePressed: (event) => { event.accepted = true; root.backRequested() }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }

    // ── Bottom Split: Actions (Left) + Overview (Right) ──────────────────────
    RowLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 44
        anchors.rightMargin: 44
        anchors.bottomMargin: 44
        spacing: 36

        // Bottom-Left: Title, Badges, Single Action Row (or Live Download Progress)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.maximumWidth: 580
            Layout.alignment: Qt.AlignBottom
            spacing: 14

            Row {
                spacing: 8

                Rectangle {
                    height: 24
                    width: storeTagLbl.implicitWidth + 16
                    radius: 12
                    readonly property bool overArt: heroImg.status === Image.Ready
                    color: overArt ? Qt.rgba(0, 0, 0, 0.62) : appSettings.secondaryContainer
                    border.color: overArt ? Qt.rgba(1, 1, 1, 0.24) : appSettings.borderColor
                    border.width: 1
                    Label {
                        id: storeTagLbl
                        anchors.centerIn: parent
                        text: root.isEpic ? "EPIC" : "GOG"
                        color: parent.overArt ? "#ffffff" : appSettings.onSecondaryContainer
                        font.pixelSize: 10
                        font.weight: Font.Bold
                        font.letterSpacing: 0.7
                    }
                }

                Rectangle {
                    visible: root.hasLinuxBuild
                    height: 24
                    width: linPillLbl.implicitWidth + 16
                    radius: 12
                    readonly property bool useDarkPill: appSettings.isEffectiveDark || heroImg.status === Image.Ready
                    color: useDarkPill ? Qt.rgba(245/255, 158/255, 11/255, 0.24) : Qt.rgba(245/255, 158/255, 11/255, 0.16)
                    border.color: useDarkPill ? Qt.rgba(245/255, 158/255, 11/255, 0.65) : Qt.rgba(180/255, 83/255, 9/255, 0.45)
                    border.width: 1
                    Label {
                        id: linPillLbl
                        anchors.centerIn: parent
                        text: "LINUX"
                        color: parent.useDarkPill ? "#fbbf24" : "#b45309"
                        font.pixelSize: 10
                        font.weight: Font.Bold
                        font.letterSpacing: 0.6
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                text: root.gameTitle
                color: appSettings.isEffectiveDark ? "#ffffff" : appSettings.textColor
                font.family: "Rubik"
                font.pixelSize: 40
                font.weight: Font.Bold
                lineHeight: 1.08
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                visible: root.developerText.length > 0 && !root.isDownloading
                text: root.developerText
                color: appSettings.isEffectiveDark ? Qt.rgba(1, 1, 1, 0.78) : appSettings.textSecColor
                font.pixelSize: 14
            }

            // Live Download Progress Block
            ColumnLayout {
                visible: root.isDownloading
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: root.isPaused ? "Paused" : (Math.round(root.downloadProgress) + "%")
                        color: appSettings.textColor
                        font.family: "Rubik"
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                    Label {
                        text: {
                            let parts = []
                            if (root.downloadedSizeText.length > 0 && root.totalDownloadSizeText.length > 0) {
                                parts.push(root.downloadedSizeText + " / " + root.totalDownloadSizeText)
                            }
                            if (!root.isPaused && root.downloadSpeedText.length > 0) parts.push(root.downloadSpeedText)
                            if (!root.isPaused && root.downloadEtaText.length > 0) parts.push(root.downloadEtaText)
                            return parts.join("  ·  ")
                        }
                        color: appSettings.textSecColor
                        font.pixelSize: 12
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 6
                    radius: 3
                    color: appSettings.isEffectiveDark ? Qt.rgba(1, 1, 1, 0.18) : Qt.rgba(0, 0, 0, 0.14)
                    Rectangle {
                        height: parent.height
                        width: parent.width * Math.max(0.0, Math.min(1.0, root.downloadProgress / 100.0))
                        radius: 3
                        color: root.isPaused ? "#f59e0b" : appSettings.accentColor
                        Behavior on width { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                    }
                }
            }

            // Action Buttons (SINGLE primary Download button, no duplicate size!)
            Row {
                spacing: 10

                M3Button {
                    id: downloadBtn
                    visible: !root.isDownloading
                    text: "Download"
                    iconSymbol: "download"
                    buttonType: "filled"
                    implicitHeight: 44
                    onClicked: root.openDownloadFlow()
                    Keys.onUpPressed: (event) => { event.accepted = true; backBtn.forceActiveFocus() }
                    Keys.onRightPressed: (event) => {
                        event.accepted = true
                        if (importBtn.visible) importBtn.forceActiveFocus()
                        else if (storePageBtn.visible) storePageBtn.forceActiveFocus()
                    }
                }

                M3Button {
                    id: importBtn
                    visible: root.isEpic && !root.isDownloading
                    text: "Import"
                    iconSymbol: "folder_open"
                    buttonType: "tonal"
                    implicitHeight: 44
                    onClicked: {
                        if (epicImportLoader.item) epicImportLoader.item.openForApp(root.epicAppName)
                        else epicImportLoader.active = true
                    }
                    Keys.onUpPressed: (event) => { event.accepted = true; backBtn.forceActiveFocus() }
                    Keys.onLeftPressed: (event) => { event.accepted = true; downloadBtn.forceActiveFocus() }
                    Keys.onRightPressed: (event) => { event.accepted = true; if (storePageBtn.visible) storePageBtn.forceActiveFocus() }
                }

                M3Button {
                    id: pauseBtn
                    visible: root.isDownloading
                    text: root.isPaused ? "Resume" : "Pause"
                    iconSymbol: root.isPaused ? "play_arrow" : "pause"
                    buttonType: "filled"
                    implicitHeight: 44
                    onClicked: {
                        if (root.isEpic && root.epicSvc) {
                            if (root.isPaused) root.epicSvc.resumeDownload(root.epicAppName)
                            else root.epicSvc.pauseDownload(root.epicAppName)
                        } else if (!root.isEpic && root.gogSvc) {
                            root.gogSvc.togglePauseDownload(root.gogGameId)
                        }
                    }
                    Keys.onUpPressed: (event) => { event.accepted = true; backBtn.forceActiveFocus() }
                    Keys.onRightPressed: (event) => { event.accepted = true; cancelDlBtn.forceActiveFocus() }
                }

                M3Button {
                    id: cancelDlBtn
                    visible: root.isDownloading
                    text: "Cancel"
                    iconSymbol: "close"
                    buttonType: "tonal"
                    implicitHeight: 44
                    onClicked: {
                        if (root.isEpic && root.epicSvc) root.epicSvc.cancelDownload(root.epicAppName)
                        else if (!root.isEpic && root.gogSvc) root.gogSvc.cancelDownload(root.gogGameId)
                    }
                    Keys.onUpPressed: (event) => { event.accepted = true; backBtn.forceActiveFocus() }
                    Keys.onLeftPressed: (event) => { event.accepted = true; pauseBtn.forceActiveFocus() }
                    Keys.onRightPressed: (event) => { event.accepted = true; if (storePageBtn.visible) storePageBtn.forceActiveFocus() }
                }

                M3Button {
                    id: storePageBtn
                    visible: root.storeUrl.length > 0
                    text: "Store Page"
                    iconSymbol: "open_in_new"
                    buttonType: "tonal"
                    implicitHeight: 44
                    onClicked: Qt.openUrlExternally(root.storeUrl)
                    Keys.onUpPressed: (event) => { event.accepted = true; backBtn.forceActiveFocus() }
                    Keys.onLeftPressed: (event) => {
                        event.accepted = true
                        if (root.isDownloading) cancelDlBtn.forceActiveFocus()
                        else if (importBtn.visible) importBtn.forceActiveFocus()
                        else downloadBtn.forceActiveFocus()
                    }
                }
            }
        }

        Item { Layout.fillWidth: true }

        // Bottom-Right: Overview Card
        Rectangle {
            Layout.alignment: Qt.AlignBottom
            Layout.preferredWidth: Math.min(420, root.width * 0.36)
            visible: root.gameDescription.length > 0 || root.developerText.length > 0 || root.dlSizeText.length > 0
            implicitHeight: overviewCol.implicitHeight + 36
            radius: 18
            color: appSettings.isEffectiveDark ? Qt.rgba(0.08, 0.08, 0.11, 0.78) : Qt.rgba(1, 1, 1, 0.84)
            border.color: appSettings.borderColor
            border.width: 1

            ColumnLayout {
                id: overviewCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 18
                spacing: 10

                Label {
                    text: "Overview"
                    color: appSettings.textColor
                    font.family: "Rubik"
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                }

                Label {
                    Layout.fillWidth: true
                    visible: root.gameDescription.length > 0
                    text: root.gameDescription
                    color: appSettings.textSecColor
                    font.pixelSize: 13
                    lineHeight: 1.35
                    wrapMode: Text.WordWrap
                    maximumLineCount: 6
                    elide: Text.ElideRight
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 1
                    color: appSettings.borderColor
                    visible: root.developerText.length > 0 || root.dlSizeText.length > 0
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    rowSpacing: 6
                    columnSpacing: 16

                    Label { visible: root.developerText.length > 0; text: "Developer"; color: appSettings.textTerColor; font.pixelSize: 12 }
                    Label { visible: root.developerText.length > 0; text: root.developerText; color: appSettings.textColor; font.pixelSize: 12; Layout.fillWidth: true; elide: Text.ElideRight }
                    Label { visible: root.dlSizeText.length > 0; text: "Download Size"; color: appSettings.textTerColor; font.pixelSize: 12 }
                    Label { visible: root.dlSizeText.length > 0; text: root.dlSizeText; color: appSettings.textColor; font.pixelSize: 12 }
                    Label { visible: root.installSizeText.length > 0; text: "Install Size"; color: appSettings.textTerColor; font.pixelSize: 12 }
                    Label { visible: root.installSizeText.length > 0; text: root.installSizeText; color: appSettings.textColor; font.pixelSize: 12 }
                }
            }
        }
    }

    // Lazy-loaded GOG install dialog (exact AddGameDialog / EpicDownloadDialog styling)
    Loader {
        id: gogDownloadLoader
        anchors.fill: parent
        active: false
        source: active ? Qt.resolvedUrl("../components/GogDownloadDialog.qml") : ""
        onLoaded: if (item) item.openForGame(root.gogGameId, root.itemData)
    }

    Connections {
        target: gogDownloadLoader.item
        function onDownloadStarted(gameId) {
            if (gameId === root.gogGameId) root.syncDownloadState()
        }
        function onClosed() {
            Qt.callLater(function() {
                if (!gogDownloadLoader.item || !gogDownloadLoader.item.visible) gogDownloadLoader.active = false
                root.focusPrimaryAction()
            })
        }
    }

    // Lazy-loaded Epic download dialog
    Loader {
        id: epicDownloadLoader
        anchors.fill: parent
        active: false
        source: active ? Qt.resolvedUrl("../components/EpicDownloadDialog.qml") : ""
        onLoaded: if (item) item.openForApp(root.epicAppName)
    }

    Connections {
        target: epicDownloadLoader.item
        function onDownloadStarted(appName) {
            if (appName === root.epicAppName) root.syncDownloadState()
        }
        function onClosed() {
            Qt.callLater(function() {
                if (!epicDownloadLoader.item || !epicDownloadLoader.item.visible) epicDownloadLoader.active = false
                root.focusPrimaryAction()
            })
        }
    }

    // Lazy-loaded Epic import dialog
    Loader {
        id: epicImportLoader
        anchors.fill: parent
        active: false
        source: active ? Qt.resolvedUrl("../components/EpicImportDialog.qml") : ""
        onLoaded: if (item) item.openForApp(root.epicAppName)
    }

    Connections {
        target: epicImportLoader.item
        function onImportStarted(appName) {
            if (appName === root.epicAppName) root.syncDownloadState()
        }
        function onClosed() {
            Qt.callLater(function() {
                if (!epicImportLoader.item || !epicImportLoader.item.visible) epicImportLoader.active = false
                root.focusPrimaryAction()
            })
        }
    }
}
