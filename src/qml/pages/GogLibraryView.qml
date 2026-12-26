import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Item {
    id: root
    objectName: "gogLibraryView"
    Layout.fillWidth: true
    Layout.fillHeight: true

    signal gameDetailsRequested(string gameId)
    signal storeGameRequested(string gogGameId)
    signal focusSidebarRequested()
    signal focusTopBarRequested()

    property bool embeddedInStores: false
    property real columnReferenceWidth: -1

    readonly property var gogSvc: uiController ? uiController.gogService : null
    readonly property bool isSignedIn: gogSvc ? gogSvc.isSignedIn : false
    readonly property bool isSyncing: gogSvc ? gogSvc.isSyncing : false
    readonly property var gogModel: gogSvc ? gogSvc.libraryModel : null
    readonly property bool hasTitleBelow: appSettings.titleVisibility === 0
    readonly property int metaHeight: hasTitleBelow ? ((appSettings.tagPosition === 0 || appSettings.tagPosition === 1) ? 52 : 32) : 0
    readonly property real effectiveColumnWidth: root.columnReferenceWidth > 0 ? root.columnReferenceWidth : gogGrid.width
    readonly property int columns: Math.max(1, Math.floor(Math.max(1, effectiveColumnWidth) / Math.max(1, appSettings.thumbScaleTarget)))
    readonly property int coverSourceWidth: Math.max(
        256,
        Math.min(512, Math.ceil((Math.max(160, appSettings.thumbScaleTarget * 1.35) * Math.max(1.0, Screen.devicePixelRatio)) / 64) * 64)
    )
    readonly property int coverSourceHeight: Math.round(coverSourceWidth * 1.5)

    function forceFocus() { gogGrid.forceActiveFocus() }

    function maybeSyncInitialLibrary() {
        if (visible && isSignedIn && gogModel && gogModel.count === 0 && !isSyncing) {
            gogSvc.syncLibrary()
        }
    }

    Component.onCompleted: maybeSyncInitialLibrary()
    onVisibleChanged: maybeSyncInitialLibrary()

    GridView {
        id: gogGrid
        anchors.fill: parent
        anchors.leftMargin: 32
        anchors.rightMargin: 32
        anchors.topMargin: 16
        anchors.bottomMargin: 24
        clip: false
        focus: true
        keyNavigationEnabled: false
        model: root.gogModel
        cellWidth: width > 1 ? Math.max(1, (width - 0.05) / root.columns) : appSettings.thumbScaleTarget
        cellHeight: Math.max(1, ((cellWidth - 16) * 1.5) + root.metaHeight)
        cacheBuffer: Math.max(320, Math.round(appSettings.thumbScaleTarget * 1.8))

        property bool isHoldingActionKey: false
        property bool holdTriggered: false

        Timer {
            id: gogHoldMenuTimer
            interval: 450
            repeat: false
            onTriggered: {
                if (gogGrid.isHoldingActionKey && gogGrid.currentItem && typeof gogGrid.currentItem.openMenu === "function") {
                    gogGrid.holdTriggered = true
                    gogGrid.currentItem.openMenu()
                }
            }
        }

        Connections {
            target: root.gogModel || null
            function onModelReset() {
                gogGrid.currentIndex = 0
                gogGrid.positionViewAtBeginning()
            }
        }

        onActiveFocusChanged: {
            if (!activeFocus) {
                gogHoldMenuTimer.stop()
                gogGrid.isHoldingActionKey = false
                gogGrid.holdTriggered = false
            }
        }

        onCurrentIndexChanged: {
            gogGrid.positionViewAtIndex(gogGrid.currentIndex, GridView.Contain)
            gogHoldMenuTimer.stop()
            gogGrid.isHoldingActionKey = false
            gogGrid.holdTriggered = false
        }

        function openCurrent() {
            if (gogGrid.currentIndex >= 0 && gogGrid.currentIndex < gogGrid.count && root.gogModel) {
                const d = root.gogModel.get(gogGrid.currentIndex)
                if (!d) return
                if (d.isInstalled && d.installedGameId) root.gameDetailsRequested(d.installedGameId)
                else if (d.gameId) root.storeGameRequested(d.gameId)
            }
        }

        Keys.onLeftPressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) { ci.closeMenu(); return }
            if (gogGrid.count === 0 || (gogGrid.currentIndex % root.columns === 0)) {
                root.focusSidebarRequested()
            } else if (gogGrid.currentIndex > 0) {
                gogGrid.currentIndex--
            }
        }
        Keys.onRightPressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) { ci.closeMenu(); return }
            if (gogGrid.currentIndex < gogGrid.count - 1) gogGrid.currentIndex++
        }
        Keys.onUpPressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) { ci.navigateMenuUp(); return }
            if (gogGrid.count === 0 || gogGrid.currentIndex < root.columns) {
                root.focusTopBarRequested()
            } else {
                gogGrid.currentIndex = Math.max(0, gogGrid.currentIndex - root.columns)
            }
        }
        Keys.onDownPressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) { ci.navigateMenuDown(); return }
            if (gogGrid.currentIndex + root.columns < gogGrid.count) {
                gogGrid.currentIndex += root.columns
            } else if (gogGrid.currentIndex < gogGrid.count - 1) {
                gogGrid.currentIndex = gogGrid.count - 1
            }
        }
        Keys.onEscapePressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) ci.closeMenu()
            else root.focusSidebarRequested()
        }
        Keys.onBackPressed: (event) => {
            event.accepted = true
            gogHoldMenuTimer.stop()
            let ci = gogGrid.currentItem
            if (ci && ci.isMenuOpen) ci.closeMenu()
            else root.focusSidebarRequested()
        }
        Keys.onMenuPressed: (event) => {
            event.accepted = true
            let ci = gogGrid.currentItem
            if (ci) ci.toggleMenu()
        }
        Keys.onPressed: (event) => {
            event.accepted = false
            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                event.accepted = true
                if (event.isAutoRepeat) return
                let ci = gogGrid.currentItem
                if (ci && ci.isMenuOpen) {
                    gogGrid.isHoldingActionKey = false
                    gogGrid.holdTriggered = false
                    gogHoldMenuTimer.stop()
                    return
                }
                gogGrid.isHoldingActionKey = true
                gogGrid.holdTriggered = false
                gogHoldMenuTimer.restart()
            } else if (event.key === Qt.Key_Backspace) {
                event.accepted = true
                let ci = gogGrid.currentItem
                if (ci && ci.isMenuOpen) ci.closeMenu()
                else root.focusSidebarRequested()
            } else if (event.key === Qt.Key_M && !event.isAutoRepeat) {
                event.accepted = true
                let ci = gogGrid.currentItem
                if (ci) ci.toggleMenu()
            }
        }
        Keys.onReleased: (event) => {
            event.accepted = false
            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                event.accepted = true
                if (event.isAutoRepeat) return
                gogHoldMenuTimer.stop()
                let ci = gogGrid.currentItem
                if (ci && ci.isMenuOpen && !gogGrid.isHoldingActionKey) {
                    if (gogGrid.holdTriggered) gogGrid.holdTriggered = false
                    else ci.triggerMenuAction()
                    return
                }
                if (gogGrid.isHoldingActionKey) {
                    gogGrid.isHoldingActionKey = false
                    if (!gogGrid.holdTriggered && (!ci || !ci.isMenuOpen)) {
                        gogGrid.openCurrent()
                    }
                    gogGrid.holdTriggered = false
                }
            }
        }

        populate: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 160; easing.type: Easing.OutCubic }
        }

        // Wrapper Item prevents QML required-property shadowing with GamePosterCard's own title/coverPath
        delegate: Item {
            id: wrap
            required property int index
            required property string gameId
            required property string title
            required property url coverPath
            required property bool hasCoverUrl
            required property bool hasWindowsBuild
            required property bool hasLinuxBuild
            required property bool isInstalled
            required property string installedGameId
            required property bool isHidden
            required property bool isDownloading
            required property bool isPaused
            required property double downloadProgress
            required property string storeUrl

            readonly property bool isMenuOpen: posterCard.isMenuOpen
            function openMenu() { posterCard.openMenu() }
            function closeMenu() { posterCard.isMenuOpen = false }
            function toggleMenu() { posterCard.toggleMenu() }
            function navigateMenuUp() { posterCard.navigateMenuUp() }
            function navigateMenuDown() { posterCard.navigateMenuDown() }
            function triggerMenuAction() { posterCard.triggerMenuAction() }

            width: gogGrid.cellWidth
            height: gogGrid.cellHeight
            z: posterCard.z

            GamePosterCard {
                id: posterCard
                anchors.fill: parent
                isTvFocused: Boolean(uiController && uiController.isKeyboardNavActive) && wrap.GridView.isCurrentItem && gogGrid.activeFocus
                title: wrap.title
                subtitle: wrap.isInstalled ? "Installed"
                    : (wrap.hasLinuxBuild && wrap.hasWindowsBuild ? "Linux · Windows"
                    : (wrap.hasLinuxBuild ? "Linux" : "Windows"))
                coverPath: wrap.coverPath
                coverSourceWidth: root.coverSourceWidth
                coverSourceHeight: root.coverSourceHeight
                tagText: wrap.hasLinuxBuild ? "LINUX" : "WINDOWS"
                tagColor: wrap.hasLinuxBuild ? appSettings.tagColorLinux : appSettings.tagColorSteamProton
                secondaryTagText: (wrap.hasLinuxBuild && wrap.hasWindowsBuild) ? "WINDOWS" : ""
                secondaryTagColor: appSettings.tagColorSteamProton
                showDownloadedBadge: wrap.isInstalled
                statusBadgeText: wrap.isHidden
                    ? "HIDDEN"
                    : (wrap.isDownloading
                        ? (wrap.isPaused ? "PAUSED" : (Math.round(wrap.downloadProgress) + "%"))
                        : "")
                statusBadgeColor: wrap.isHidden
                    ? "#94a3b8"
                    : (wrap.isPaused ? "#f59e0b" : appSettings.accentColor)
                statusBadgeTextColor: (wrap.isHidden || wrap.isPaused)
                    ? "#0f0f11"
                    : appSettings.onPrimary
                hoverActionPrompt: wrap.isInstalled ? "Click to manage" : "Click to view"
                placeholderIcon: "qrc:/tsuki_app/icons/stores/gog.svg"
                menuActions: {
                    let acts = [
                        { id: "view", label: wrap.isInstalled ? "Details" : "View", icon: "qrc:/tsuki_app/icons/actions/edit.svg" }
                    ]
                    if (wrap.storeUrl.length > 0) {
                        acts.push({ id: "store", label: "Store Page", icon: "qrc:/tsuki_app/icons/actions/shortcut.svg" })
                    }
                    acts.push({
                        id: "hide",
                        label: wrap.isHidden ? "Unhide" : "Hide",
                        icon: wrap.isHidden
                            ? "qrc:/tsuki_app/icons/actions/visibility.svg"
                            : "qrc:/tsuki_app/icons/actions/visibility_off.svg"
                    })
                    return acts
                }

                function ensureCoverRequested() {
                    if (wrap.coverPath.toString().length === 0 && wrap.hasCoverUrl && root.gogSvc) {
                        root.gogSvc.requestCoverArtwork(wrap.gameId)
                    }
                }
                Component.onCompleted: ensureCoverRequested()
                Connections {
                    target: wrap
                    function onHasCoverUrlChanged() { posterCard.ensureCoverRequested() }
                    function onCoverPathChanged() { posterCard.ensureCoverRequested() }
                }
                onCoverError: {
                    if (root.gogSvc) root.gogSvc.requestCoverArtwork(wrap.gameId)
                }
                onClicked: {
                    gogGrid.currentIndex = wrap.index
                    gogGrid.forceActiveFocus()
                    if (wrap.isInstalled) root.gameDetailsRequested(wrap.installedGameId)
                    else root.storeGameRequested(wrap.gameId)
                }
                onMenuActionTriggered: (actionId) => {
                    if (actionId === "view") {
                        if (wrap.isInstalled) root.gameDetailsRequested(wrap.installedGameId)
                        else root.storeGameRequested(wrap.gameId)
                    } else if (actionId === "store" && root.gogSvc) {
                        root.gogSvc.openStorePage(wrap.gameId)
                    } else if (actionId === "hide" && root.gogSvc) {
                        root.gogSvc.setGameHidden(wrap.gameId, !wrap.isHidden)
                    }
                }
            }
        }

        ScrollBar.vertical: gogScrollBar
    }

    ScrollBar {
        id: gogScrollBar
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.topMargin: 16
        anchors.bottomMargin: 24
        policy: ScrollBar.AsNeeded
    }

    Column {
        anchors.centerIn: parent
        spacing: 8
        visible: gogGrid.count === 0
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.isSyncing ? "Syncing library…" : "No games found"
            color: appSettings.textColor
            font.pixelSize: 18
            font.weight: Font.Medium
        }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.isSyncing ? "Fetching your GOG games." : "Refresh or change filter to see games."
            color: appSettings.textSecColor
            font.pixelSize: 13
        }
    }
}
