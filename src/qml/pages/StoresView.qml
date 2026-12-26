import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Effects
import "../components"

Item {
    id: root
    objectName: "storesView"
    Layout.fillWidth: true
    Layout.fillHeight: true

    signal gameDetailsRequested(string gameId, string epicAppName)
    signal storeGameRequested(string storeType, string storeItemId)
    signal focusSidebarRequested()

    property string activeStore: "epic" // "epic" or "gog"
    property real columnReferenceWidth: -1

    readonly property var epicSvc: uiController ? uiController.epicService : null
    readonly property var gogSvc: uiController ? uiController.gogService : null
    readonly property bool isEpic: root.activeStore === "epic"
    readonly property var activeModel: isEpic
        ? (epicSvc ? epicSvc.libraryModel : null)
        : (gogSvc ? gogSvc.libraryModel : null)
    readonly property bool isSignedIn: isEpic
        ? Boolean(epicSvc && epicSvc.isSignedIn)
        : Boolean(gogSvc && gogSvc.isSignedIn)
    readonly property bool isSigningIn: isEpic
        ? Boolean(epicSvc && epicSvc.isSigningIn)
        : Boolean(gogSvc && gogSvc.isSigningIn)
    readonly property bool isSyncing: isEpic
        ? Boolean(epicSvc && epicSvc.isSyncing)
        : Boolean(gogSvc && gogSvc.isSyncing)
    readonly property int gameCount: activeModel ? activeModel.count : 0
    readonly property bool showLibraryControls: root.isSignedIn && (root.gameCount > 0 || (searchField.text.length > 0) || (gogFilterValue.length > 0))
    readonly property string gogFilterValue: (!isEpic && gogSvc && gogSvc.libraryModel) ? gogSvc.libraryModel.platformFilter : ""
    readonly property string accountName: isEpic
        ? (epicSvc && epicSvc.accountDisplayName.length > 0 ? epicSvc.accountDisplayName : "Epic")
        : (gogSvc && gogSvc.accountDisplayName.length > 0 ? gogSvc.accountDisplayName : "GOG")
    readonly property string currentAuthError: isEpic
        ? (epicSvc ? epicSvc.authError : "")
        : (gogSvc ? gogSvc.authError : "")

    readonly property var sortOptions: [
        { label: "Title (A → Z)",   mode: 0 },
        { label: "Installed First", mode: 1 },
        { label: "Title (Z → A)",   mode: 2 }
    ]

    readonly property var gogFilterOptions: [
        { label: "All Games",    val: "" },
        { label: "Linux Only",   val: "linux" },
        { label: "Windows Only", val: "windows" }
    ]

    function currentSortName() {
        const m = activeModel ? activeModel.sortMode : 0
        let base = m === 1 ? "Installed" : (m === 2 ? "Z → A" : "A → Z")
        if (activeModel && activeModel.showHidden) base += " · Hidden"
        return base
    }

    function currentFilterName() {
        if (gogFilterValue === "linux") return "Linux Only"
        if (gogFilterValue === "windows") return "Windows Only"
        return "All Games"
    }

    onIsSignedInChanged: {
        if (isSignedIn && signInPopup.visible) signInPopup.close()
        accountPill.cancelSignOutHold(false)
        Qt.callLater(updateClipboardWatch)
    }
    onActiveStoreChanged: {
        searchField.text = activeModel ? (activeModel.searchQuery || "") : ""
        sortPopup.close()
        filterPopup.close()
        accountPill.cancelSignOutHold(false)
        Qt.callLater(updateClipboardWatch)
    }
    onVisibleChanged: {
        if (!visible) accountPill.cancelSignOutHold(false)
        Qt.callLater(updateClipboardWatch)
    }

    function isAnyModalOpen() {
        return signInPopup.visible || filterPopup.visible || sortPopup.visible
    }

    function isTextInputActive() {
        return searchField.activeFocus || (signInPopup.visible && tokenField.isEditing)
    }

    function updateClipboardWatch() {
        if (root.gogSvc) {
            root.gogSvc.setClipboardWatchActive(root.visible && !root.isEpic && !root.isSignedIn && signInPopup.visible)
        }
    }

    function openSignInPopup() {
        tokenField.text = ""
        signInPopup.open()
        updateClipboardWatch()
        Qt.callLater(function() { openBrowserBtn.forceActiveFocus() })
    }

    function forceFocus() {
        if (root.isSignedIn && storeLoader.item && typeof storeLoader.item.forceFocus === "function") {
            storeLoader.item.forceFocus()
        } else {
            storePills.forceActiveFocus()
        }
    }

    function focusTopBar() {
        if (root.showLibraryControls) searchTile.forceActiveFocus()
        else storePills.forceActiveFocus()
    }

    function activateSearch() {
        if (root.showLibraryControls) {
            searchField.forceActiveFocus()
            searchField.selectAll()
        }
    }

    function triggerRefresh() {
        if (root.isEpic && root.epicSvc) {
            root.epicSvc.syncLibrary()
            root.epicSvc.checkForUpdates()
        } else if (!root.isEpic && root.gogSvc) {
            root.gogSvc.syncLibrary()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ── Unified Fixed Topbar ─────────────────────────────────────────────
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 84
            color: "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 32
                anchors.rightMargin: 32
                spacing: 12

                // Search Pill
                Rectangle {
                    id: searchTile
                    focus: true
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: 340
                    Layout.preferredHeight: 40
                    Layout.minimumWidth: 200
                    Layout.maximumWidth: 460
                    radius: 20
                    enabled: root.showLibraryControls
                    opacity: root.showLibraryControls ? 1.0 : 0.0
                    scale: root.showLibraryControls ? 1.0 : 0.92
                    readonly property bool isTileFocused: searchTile.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
                    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                    Behavior on scale { NumberAnimation { duration: 260; easing.type: Easing.OutBack; easing.overshoot: 1.1 } }

                    color: appSettings.inputColor
                    border.color: (searchField.activeFocus || isTileFocused) ? appSettings.accentColor : appSettings.borderColor
                    border.width: (searchField.activeFocus || isTileFocused) ? 2 : 1
                    Behavior on border.color { ColorAnimation { duration: 150 } }

                    Keys.onLeftPressed: (event) => {
                        if (!searchField.activeFocus) { event.accepted = true; root.focusSidebarRequested() }
                    }
                    Keys.onRightPressed: (event) => {
                        if (!searchField.activeFocus) {
                            event.accepted = true
                            if (filterBtn.visible) filterBtn.forceActiveFocus()
                            else if (sortBtn.visible) sortBtn.forceActiveFocus()
                            else storePills.forceActiveFocus()
                        }
                    }
                    Keys.onDownPressed: (event) => { event.accepted = true; root.forceFocus() }
                    Keys.onReturnPressed: (event) => { event.accepted = true; searchField.forceActiveFocus() }
                    Keys.onEnterPressed: (event) => { event.accepted = true; searchField.forceActiveFocus() }
                    Keys.onSpacePressed: (event) => { if (!searchField.activeFocus) { event.accepted = true; searchField.forceActiveFocus() } }
                    Keys.onEscapePressed: (event) => { event.accepted = true; root.forceFocus() }
                    Keys.onBackPressed: (event) => { event.accepted = true; root.focusSidebarRequested() }
                    Keys.onPressed: (event) => {
                        if (!searchField.activeFocus && event.key === Qt.Key_Backspace) {
                            event.accepted = true
                            root.focusSidebarRequested()
                        }
                    }

                    YIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 14
                        size: 18
                        source: "qrc:/tsuki_app/icons/actions/search.svg"
                        color: (searchField.activeFocus || searchTile.isTileFocused) ? appSettings.accentColor : appSettings.textSecColor
                    }

                    TextField {
                        id: searchField
                        anchors.fill: parent
                        leftPadding: 42
                        rightPadding: text.length > 0 ? 36 : 14
                        color: appSettings.textColor
                        font.pixelSize: 13
                        background: null
                        verticalAlignment: Text.AlignVCenter
                        selectByMouse: true
                        renderType: Text.QtRendering
                        placeholderText: root.isEpic ? "Search Epic Games library…" : "Search GOG library…"
                        placeholderTextColor: appSettings.textTerColor
                        onTextChanged: {
                            if (root.activeModel) root.activeModel.searchQuery = text
                        }
                        Keys.onEscapePressed: (event) => {
                            event.accepted = true
                            if (searchField.text.length > 0) searchTile.forceActiveFocus()
                            else root.forceFocus()
                        }
                        Keys.onDownPressed: (event) => { event.accepted = true; root.forceFocus() }
                        onAccepted: root.forceFocus()
                    }

                    ToolButton {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        implicitWidth: 28; implicitHeight: 28
                        visible: searchField.text.length > 0
                        focusPolicy: Qt.NoFocus
                        background: Rectangle {
                            radius: 14
                            color: appSettings.surfaceAltColor
                            opacity: parent.hovered ? 1.0 : 0.0
                        }
                        contentItem: YIcon {
                            anchors.centerIn: parent
                            size: 14
                            source: "qrc:/tsuki_app/icons/actions/close.svg"
                            color: appSettings.textSecColor
                        }
                        onClicked: { searchField.clear(); searchField.forceActiveFocus() }
                    }
                }

                Item { Layout.fillWidth: true }

                // GOG-Only Platform Filter Dropdown
                Button {
                    id: filterBtn
                    padding: 0
                    visible: !root.isEpic && root.showLibraryControls
                    opacity: visible ? 1.0 : 0.0
                    scale: visible ? 1.0 : 0.85
                    property int focusedIdx: 0
                    readonly property bool kbFocused: filterBtn.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
                    Behavior on scale { NumberAnimation { duration: 260; easing.type: Easing.OutBack; easing.overshoot: 1.2 } }
                    Behavior on opacity { NumberAnimation { duration: 150 } }
                    Layout.alignment: Qt.AlignVCenter
                    implicitHeight: 40
                    implicitWidth: Math.max(114, filterInner.implicitWidth + 32)
                    readonly property bool isFilterActive: root.gogFilterValue.length > 0

                    Keys.onLeftPressed: (event) => { if (!filterPopup.visible) { event.accepted = true; searchTile.forceActiveFocus() } }
                    Keys.onRightPressed: (event) => { if (!filterPopup.visible) { event.accepted = true; sortBtn.forceActiveFocus() } }
                    Keys.onUpPressed: (event) => {
                        if (filterPopup.visible) { event.accepted = true; filterBtn.focusedIdx = (filterBtn.focusedIdx - 1 + root.gogFilterOptions.length) % root.gogFilterOptions.length }
                    }
                    Keys.onDownPressed: (event) => {
                        event.accepted = true
                        if (filterPopup.visible) filterBtn.focusedIdx = (filterBtn.focusedIdx + 1) % root.gogFilterOptions.length
                        else root.forceFocus()
                    }
                    Keys.onReturnPressed: (event) => {
                        event.accepted = true
                        if (filterPopup.visible) {
                            if (root.gogSvc && root.gogSvc.libraryModel) root.gogSvc.libraryModel.platformFilter = root.gogFilterOptions[filterBtn.focusedIdx].val
                            filterPopup.close()
                        } else { filterBtn.focusedIdx = 0; filterPopup.open() }
                    }
                    Keys.onEnterPressed: (event) => {
                        event.accepted = true
                        if (filterPopup.visible) {
                            if (root.gogSvc && root.gogSvc.libraryModel) root.gogSvc.libraryModel.platformFilter = root.gogFilterOptions[filterBtn.focusedIdx].val
                            filterPopup.close()
                        } else { filterBtn.focusedIdx = 0; filterPopup.open() }
                    }
                    Keys.onSpacePressed: (event) => {
                        event.accepted = true
                        if (filterPopup.visible) {
                            if (root.gogSvc && root.gogSvc.libraryModel) root.gogSvc.libraryModel.platformFilter = root.gogFilterOptions[filterBtn.focusedIdx].val
                            filterPopup.close()
                        } else { filterBtn.focusedIdx = 0; filterPopup.open() }
                    }
                    Keys.onEscapePressed: (event) => { event.accepted = true; if (filterPopup.visible) filterPopup.close(); else root.forceFocus() }
                    Keys.onBackPressed: (event) => { event.accepted = true; if (filterPopup.visible) filterPopup.close(); else root.focusSidebarRequested() }

                    background: Rectangle {
                        radius: height / 2
                        color: filterBtn.isFilterActive
                            ? appSettings.secondaryContainer
                            : ((filterHover.hovered || filterPopup.visible) ? appSettings.surfaceContainerHighest : appSettings.surfaceContainerHigh)
                        border.color: appSettings.accentColor
                        border.width: (filterPopup.visible || filterBtn.kbFocused) ? 2 : 0
                        Behavior on color { ColorAnimation { duration: 120 } }
                    }
                    contentItem: Item {
                        implicitWidth: filterInner.implicitWidth
                        implicitHeight: 40
                        Row {
                            id: filterInner
                            anchors.centerIn: parent
                            spacing: 8
                            YIcon {
                                anchors.verticalCenter: parent.verticalCenter
                                size: 16
                                source: "qrc:/tsuki_app/icons/actions/tune.svg"
                                color: filterBtn.isFilterActive ? appSettings.onSecondaryContainer : appSettings.textSecColor
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                text: root.currentFilterName()
                                color: filterBtn.isFilterActive ? appSettings.onSecondaryContainer : appSettings.textColor
                                font.family: "Rubik"
                                font.pixelSize: 13
                                font.weight: Font.Medium
                            }
                            YIcon {
                                anchors.verticalCenter: parent.verticalCenter
                                size: 18
                                symbol: "keyboard_arrow_down"
                                color: filterBtn.isFilterActive ? appSettings.onSecondaryContainer : appSettings.textSecColor
                                rotation: filterPopup.visible ? 180 : 0
                                Behavior on rotation { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
                            }
                        }
                    }
                    HoverHandler { id: filterHover; cursorShape: Qt.PointingHandCursor }
                    onClicked: filterPopup.visible ? filterPopup.close() : filterPopup.open()

                    Popup {
                        id: filterPopup
                        y: filterBtn.height + 4
                        x: filterBtn.width - width
                        width: Math.max(filterBtn.width, 196)
                        padding: 6
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside | Popup.CloseOnPressOutsideParent
                        onClosed: if (uiController && uiController.isKeyboardNavActive) filterBtn.forceActiveFocus()
                        background: Rectangle {
                            color: appSettings.surfaceContainer
                            radius: 16
                            layer.enabled: filterPopup.visible
                            layer.effect: MultiEffect {
                                shadowEnabled: true
                                shadowColor: Qt.rgba(0, 0, 0, appSettings.isEffectiveDark ? 0.45 : 0.18)
                                shadowBlur: 0.6
                                shadowVerticalOffset: 4
                            }
                        }
                        contentItem: Column {
                            spacing: 2
                            Repeater {
                                model: root.gogFilterOptions
                                delegate: Item {
                                    id: fRow
                                    required property int index
                                    required property var modelData
                                    width: filterPopup.width - 12
                                    height: 36
                                    readonly property bool isSel: root.gogFilterValue === modelData.val
                                    readonly property bool isKb: Boolean(uiController && uiController.isKeyboardNavActive) && filterBtn.focusedIdx === index
                                    Rectangle {
                                        anchors.fill: parent
                                        radius: 18
                                        color: fRow.isSel ? appSettings.secondaryContainer : ((fMA.containsMouse || fRow.isKb) ? appSettings.surfaceContainerHighest : "transparent")
                                        border.color: appSettings.accentColor
                                        border.width: (fRow.isKb && !fRow.isSel) ? 1.5 : 0
                                    }
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 14
                                        anchors.rightMargin: 14
                                        Label {
                                            Layout.fillWidth: true
                                            text: fRow.modelData.label
                                            color: fRow.isSel ? appSettings.onSecondaryContainer : appSettings.textColor
                                            font.family: "Rubik"
                                            font.pixelSize: 13
                                            font.weight: fRow.isSel ? Font.DemiBold : Font.Normal
                                        }
                                        YIcon { size: 16; symbol: "check"; color: appSettings.onSecondaryContainer; visible: fRow.isSel }
                                    }
                                    MouseArea {
                                        id: fMA
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (root.gogSvc && root.gogSvc.libraryModel) {
                                                root.gogSvc.libraryModel.platformFilter = fRow.modelData.val
                                            }
                                            filterPopup.close()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // M3 Pill Sort & Show Hidden Dropdown
                Button {
                    id: sortBtn
                    padding: 0
                    visible: root.showLibraryControls
                    opacity: visible ? 1.0 : 0.0
                    scale: visible ? 1.0 : 0.85
                    property int focusedIdx: 0
                    readonly property int popupItemCount: root.sortOptions.length + 1
                    readonly property bool kbFocused: sortBtn.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
                    Behavior on scale { NumberAnimation { duration: 260; easing.type: Easing.OutBack; easing.overshoot: 1.2 } }
                    Behavior on opacity { NumberAnimation { duration: 150 } }
                    Layout.alignment: Qt.AlignVCenter
                    implicitHeight: 40
                    implicitWidth: Math.max(112, sortInner.implicitWidth + 32)
                    readonly property bool showingHidden: Boolean(root.activeModel && root.activeModel.showHidden)

                    function selectPopupItem() {
                        if (focusedIdx === root.sortOptions.length) {
                            if (root.activeModel) root.activeModel.showHidden = !root.activeModel.showHidden
                        } else if (root.activeModel) {
                            root.activeModel.sortMode = root.sortOptions[focusedIdx].mode
                            sortPopup.close()
                        }
                    }

                    Keys.onLeftPressed: (event) => {
                        if (!sortPopup.visible) {
                            event.accepted = true
                            if (filterBtn.visible) filterBtn.forceActiveFocus()
                            else searchTile.forceActiveFocus()
                        }
                    }
                    Keys.onRightPressed: (event) => { if (!sortPopup.visible) { event.accepted = true; refreshBtn.forceActiveFocus() } }
                    Keys.onUpPressed: (event) => {
                        if (sortPopup.visible) { event.accepted = true; sortBtn.focusedIdx = (sortBtn.focusedIdx - 1 + sortBtn.popupItemCount) % sortBtn.popupItemCount }
                    }
                    Keys.onDownPressed: (event) => {
                        event.accepted = true
                        if (sortPopup.visible) sortBtn.focusedIdx = (sortBtn.focusedIdx + 1) % sortBtn.popupItemCount
                        else root.forceFocus()
                    }
                    Keys.onReturnPressed: (event) => {
                        event.accepted = true
                        if (sortPopup.visible) sortBtn.selectPopupItem()
                        else { sortBtn.focusedIdx = 0; sortPopup.open() }
                    }
                    Keys.onEnterPressed: (event) => {
                        event.accepted = true
                        if (sortPopup.visible) sortBtn.selectPopupItem()
                        else { sortBtn.focusedIdx = 0; sortPopup.open() }
                    }
                    Keys.onSpacePressed: (event) => {
                        event.accepted = true
                        if (sortPopup.visible) sortBtn.selectPopupItem()
                        else { sortBtn.focusedIdx = 0; sortPopup.open() }
                    }
                    Keys.onEscapePressed: (event) => { event.accepted = true; if (sortPopup.visible) sortPopup.close(); else root.forceFocus() }
                    Keys.onBackPressed: (event) => { event.accepted = true; if (sortPopup.visible) sortPopup.close(); else root.focusSidebarRequested() }

                    background: Rectangle {
                        radius: height / 2
                        color: sortBtn.showingHidden
                            ? appSettings.secondaryContainer
                            : ((sortHover.hovered || sortPopup.visible) ? appSettings.surfaceContainerHighest : appSettings.surfaceContainerHigh)
                        border.color: appSettings.accentColor
                        border.width: (sortPopup.visible || sortBtn.kbFocused) ? 2 : 0
                        Behavior on color { ColorAnimation { duration: 120 } }
                    }
                    contentItem: Item {
                        implicitWidth: sortInner.implicitWidth
                        implicitHeight: 40
                        Row {
                            id: sortInner
                            anchors.centerIn: parent
                            spacing: 8
                            YIcon {
                                anchors.verticalCenter: parent.verticalCenter
                                size: 17
                                symbol: "sort"
                                color: sortBtn.showingHidden ? appSettings.onSecondaryContainer : appSettings.textSecColor
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                text: root.currentSortName()
                                color: sortBtn.showingHidden ? appSettings.onSecondaryContainer : appSettings.textColor
                                font.family: "Rubik"
                                font.pixelSize: 13
                                font.weight: Font.Medium
                            }
                            YIcon {
                                anchors.verticalCenter: parent.verticalCenter
                                size: 18
                                symbol: "keyboard_arrow_down"
                                color: sortBtn.showingHidden ? appSettings.onSecondaryContainer : appSettings.textSecColor
                                rotation: sortPopup.visible ? 180 : 0
                                Behavior on rotation { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
                            }
                        }
                    }
                    HoverHandler { id: sortHover; cursorShape: Qt.PointingHandCursor }
                    onClicked: sortPopup.visible ? sortPopup.close() : sortPopup.open()

                    Popup {
                        id: sortPopup
                        y: sortBtn.height + 4
                        x: sortBtn.width - width
                        width: Math.max(sortBtn.width, 224)
                        padding: 6
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside | Popup.CloseOnPressOutsideParent
                        onClosed: if (uiController && uiController.isKeyboardNavActive) sortBtn.forceActiveFocus()
                        background: Rectangle {
                            color: appSettings.surfaceContainer
                            radius: 16
                            layer.enabled: sortPopup.visible
                            layer.effect: MultiEffect {
                                shadowEnabled: true
                                shadowColor: Qt.rgba(0, 0, 0, appSettings.isEffectiveDark ? 0.45 : 0.18)
                                shadowBlur: 0.6
                                shadowVerticalOffset: 4
                            }
                        }
                        contentItem: Column {
                            spacing: 2
                            Repeater {
                                model: root.sortOptions
                                delegate: Item {
                                    id: sRow
                                    required property int index
                                    required property var modelData
                                    width: sortPopup.width - 12
                                    height: 36
                                    readonly property bool isSel: Boolean(root.activeModel && root.activeModel.sortMode === modelData.mode)
                                    readonly property bool isKb: Boolean(uiController && uiController.isKeyboardNavActive) && sortBtn.focusedIdx === index
                                    Rectangle {
                                        anchors.fill: parent
                                        radius: 18
                                        color: sRow.isSel ? appSettings.secondaryContainer : ((sMA.containsMouse || sRow.isKb) ? appSettings.surfaceContainerHighest : "transparent")
                                        border.color: appSettings.accentColor
                                        border.width: (sRow.isKb && !sRow.isSel) ? 1.5 : 0
                                    }
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 14
                                        anchors.rightMargin: 14
                                        Label {
                                            Layout.fillWidth: true
                                            text: sRow.modelData.label
                                            color: sRow.isSel ? appSettings.onSecondaryContainer : appSettings.textColor
                                            font.family: "Rubik"
                                            font.pixelSize: 13
                                            font.weight: sRow.isSel ? Font.DemiBold : Font.Normal
                                        }
                                        YIcon { size: 16; symbol: "check"; color: appSettings.onSecondaryContainer; visible: sRow.isSel }
                                    }
                                    MouseArea {
                                        id: sMA
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (root.activeModel) root.activeModel.sortMode = sRow.modelData.mode
                                            sortPopup.close()
                                        }
                                    }
                                }
                            }
                            Item {
                                width: sortPopup.width - 12; height: 9
                                Rectangle { anchors.verticalCenter: parent.verticalCenter; anchors.left: parent.left; anchors.right: parent.right; anchors.leftMargin: 10; anchors.rightMargin: 10; height: 1; color: appSettings.borderColor }
                            }
                            Item {
                                id: hiddenRow
                                width: sortPopup.width - 12
                                height: 36
                                readonly property bool isSel: Boolean(root.activeModel && root.activeModel.showHidden)
                                readonly property bool isKb: Boolean(uiController && uiController.isKeyboardNavActive) && sortBtn.focusedIdx === root.sortOptions.length
                                Rectangle {
                                    anchors.fill: parent
                                    radius: 18
                                    color: hiddenRow.isSel ? appSettings.secondaryContainer : ((hMA.containsMouse || hiddenRow.isKb) ? appSettings.surfaceContainerHighest : "transparent")
                                    border.color: appSettings.accentColor
                                    border.width: (hiddenRow.isKb && !hiddenRow.isSel) ? 1.5 : 0
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 14
                                    anchors.rightMargin: 14
                                    Label {
                                        Layout.fillWidth: true
                                        text: (root.activeModel && root.activeModel.hiddenCount > 0)
                                            ? ("Show Hidden (" + root.activeModel.hiddenCount + ")") : "Show Hidden"
                                        color: hiddenRow.isSel ? appSettings.onSecondaryContainer : appSettings.textColor
                                        font.family: "Rubik"
                                        font.pixelSize: 13
                                        font.weight: hiddenRow.isSel ? Font.DemiBold : Font.Normal
                                    }
                                    YIcon { size: 16; symbol: "check"; color: appSettings.onSecondaryContainer; visible: hiddenRow.isSel }
                                }
                                MouseArea {
                                    id: hMA
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (root.activeModel) root.activeModel.showHidden = !root.activeModel.showHidden
                                    }
                                }
                            }
                        }
                    }
                }

                // Refresh Button
                Rectangle {
                    id: refreshBtn
                    focus: true
                    visible: root.showLibraryControls
                    opacity: visible ? 1.0 : 0.0
                    scale: visible ? 1.0 : 0.85
                    readonly property bool kbFocused: refreshBtn.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
                    Behavior on scale { NumberAnimation { duration: 260; easing.type: Easing.OutBack; easing.overshoot: 1.2 } }
                    Behavior on opacity { NumberAnimation { duration: 150 } }
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 40; implicitHeight: 40; radius: 20
                    color: (refHover.hovered || kbFocused) ? appSettings.surfaceContainerHighest : appSettings.surfaceContainerHigh
                    border.color: appSettings.accentColor
                    border.width: kbFocused ? 2 : 0
                    HoverHandler { id: refHover; cursorShape: Qt.PointingHandCursor }
                    Keys.onLeftPressed: (event) => { event.accepted = true; sortBtn.forceActiveFocus() }
                    Keys.onRightPressed: (event) => { event.accepted = true; storePills.forceActiveFocus() }
                    Keys.onDownPressed: (event) => { event.accepted = true; root.forceFocus() }
                    Keys.onReturnPressed: (event) => { event.accepted = true; root.triggerRefresh() }
                    Keys.onEnterPressed: (event) => { event.accepted = true; root.triggerRefresh() }
                    Keys.onSpacePressed: (event) => { event.accepted = true; root.triggerRefresh() }
                    Keys.onEscapePressed: (event) => { event.accepted = true; root.forceFocus() }
                    Keys.onBackPressed: (event) => { event.accepted = true; root.focusSidebarRequested() }
                    YIcon {
                        anchors.centerIn: parent
                        symbol: "refresh"
                        size: 18
                        color: (root.isSyncing || refHover.hovered || refreshBtn.kbFocused) ? appSettings.accentColor : appSettings.textColor
                        RotationAnimation on rotation {
                            from: 0; to: 360; duration: 900; loops: Animation.Infinite
                            running: root.isSyncing
                        }
                    }
                    M3ToolTip { visible: refHover.hovered; text: root.isSyncing ? "Syncing…" : "Refresh library" }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.triggerRefresh()
                    }
                }

                // Store Switcher Pills
                StoreSwitcherPills {
                    id: storePills
                    Layout.alignment: Qt.AlignVCenter
                    activeStore: root.activeStore
                    onStoreSelected: (storeId) => root.activeStore = storeId
                    onMoveLeftRequested: {
                        if (refreshBtn.visible) refreshBtn.forceActiveFocus()
                        else if (sortBtn.visible) sortBtn.forceActiveFocus()
                        else if (filterBtn.visible) filterBtn.forceActiveFocus()
                        else if (searchTile.enabled) searchTile.forceActiveFocus()
                        else root.focusSidebarRequested()
                    }
                    onMoveRightRequested: accountPill.forceActiveFocus()
                    onMoveDownRequested: root.forceFocus()
                    onBackRequested: root.focusSidebarRequested()
                }

                // Account Pill / Sign In Button (with Hold-to-Sign-Out)
                Rectangle {
                    id: accountPill
                    objectName: "storesAccountPill"
                    focus: true
                    Layout.alignment: Qt.AlignVCenter
                    implicitHeight: 40
                    implicitWidth: root.isSignedIn ? (signedInRow.implicitWidth + 24) : (signInBtnLabel.implicitWidth + 32)
                    radius: 20
                    readonly property bool kbFocused: accountPill.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)
                    property bool isHoldingSignOut: false
                    property real signOutHoldProgress: 0.0
                    property bool signOutTriggered: false
                    property bool showHoldHint: false

                    color: root.isSignedIn ? appSettings.surfaceContainerHigh : appSettings.accentColor
                    border.color: kbFocused
                        ? (isHoldingSignOut ? "#ef4444" : (root.isSignedIn ? appSettings.accentColor : "#ffffff"))
                        : (root.isSignedIn ? appSettings.borderColor : "transparent")
                    border.width: kbFocused ? 2 : (root.isSignedIn ? 1 : 0)
                    scale: (accSignInMA.pressed || isHoldingSignOut) ? 0.96 : (kbFocused ? 1.03 : 1.0)
                    Behavior on implicitWidth { NumberAnimation { duration: 240; easing.type: Easing.OutBack; easing.overshoot: 1.08 } }
                    Behavior on color { ColorAnimation { duration: 150 } }
                    Behavior on scale { SpringAnimation { spring: 5.0; damping: 0.28 } }

                    function performSignOut() {
                        signOutHoldProgress = 0.0
                        if (root.isEpic && root.epicSvc) root.epicSvc.signOut()
                        else if (!root.isEpic && root.gogSvc) root.gogSvc.signOut()
                    }

                    function startSignOutHold() {
                        if (!root.isSignedIn || isHoldingSignOut) return
                        signOutTriggered = false
                        showHoldHint = false
                        holdHintTimer.stop()
                        isHoldingSignOut = true
                        signOutResetAnim.stop()
                        signOutFillAnim.from = signOutHoldProgress
                        signOutFillAnim.duration = Math.max(120, Math.round(850 * (1.0 - signOutHoldProgress)))
                        signOutFillAnim.start()
                    }

                    function cancelSignOutHold(showHintIfQuick) {
                        if (!isHoldingSignOut) {
                            if (!showHintIfQuick) {
                                signOutFillAnim.stop()
                                signOutResetAnim.stop()
                                signOutHoldProgress = 0.0
                                showHoldHint = false
                                holdHintTimer.stop()
                            }
                            return
                        }
                        const wasQuick = !signOutTriggered && signOutHoldProgress < 0.98
                        isHoldingSignOut = false
                        signOutFillAnim.stop()
                        signOutResetAnim.from = signOutHoldProgress
                        signOutResetAnim.start()
                        if (showHintIfQuick && wasQuick) {
                            showHoldHint = true
                            holdHintTimer.restart()
                        }
                    }

                    onActiveFocusChanged: {
                        if (!activeFocus && isHoldingSignOut) cancelSignOutHold(false)
                    }

                    Timer {
                        id: holdHintTimer
                        interval: 1400
                        repeat: false
                        onTriggered: accountPill.showHoldHint = false
                    }

                    NumberAnimation {
                        id: signOutFillAnim
                        target: accountPill
                        property: "signOutHoldProgress"
                        to: 1.0
                        duration: 850
                        easing.type: Easing.InOutQuad
                        onFinished: {
                            if (accountPill.isHoldingSignOut && accountPill.signOutHoldProgress >= 0.99) {
                                accountPill.signOutTriggered = true
                                accountPill.isHoldingSignOut = false
                                accountPill.showHoldHint = false
                                holdHintTimer.stop()
                                accountPill.performSignOut()
                            }
                        }
                    }

                    NumberAnimation {
                        id: signOutResetAnim
                        target: accountPill
                        property: "signOutHoldProgress"
                        to: 0.0
                        duration: 180
                        easing.type: Easing.OutCubic
                    }

                    Keys.onLeftPressed: (event) => { event.accepted = true; cancelSignOutHold(false); storePills.forceActiveFocus() }
                    Keys.onDownPressed: (event) => { event.accepted = true; cancelSignOutHold(false); root.forceFocus() }
                    Keys.onEscapePressed: (event) => { event.accepted = true; cancelSignOutHold(false); root.forceFocus() }
                    Keys.onBackPressed: (event) => { event.accepted = true; cancelSignOutHold(false); root.focusSidebarRequested() }
                    Keys.onPressed: (event) => {
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                            event.accepted = true
                            if (event.isAutoRepeat) return
                            if (!root.isSignedIn) root.openSignInPopup()
                            else accountPill.startSignOutHold()
                        }
                    }
                    Keys.onReleased: (event) => {
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                            event.accepted = true
                            if (event.isAutoRepeat) return
                            if (root.isSignedIn) accountPill.cancelSignOutHold(true)
                        }
                    }

                    Label {
                        id: signInBtnLabel
                        visible: !root.isSignedIn
                        anchors.centerIn: parent
                        text: "Sign In"
                        color: appSettings.onPrimary
                        font.family: "Rubik"
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    MouseArea {
                        id: accSignInMA
                        anchors.fill: parent
                        enabled: !root.isSignedIn
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.openSignInPopup()
                    }

                    RowLayout {
                        id: signedInRow
                        visible: root.isSignedIn
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 8
                        spacing: 10
                        YIcon { symbol: "person"; size: 16; color: appSettings.accentColor }
                        Label {
                            Layout.maximumWidth: 140
                            text: root.accountName
                            color: appSettings.textColor
                            font.family: "Rubik"
                            font.pixelSize: 13
                            font.weight: Font.Medium
                            elide: Text.ElideRight
                        }

                        // Hold-to-Sign-Out Pill (pixel-perfect rounded mask, fixed width, tooltip hint)
                        Item {
                            id: signOutHoldBtn
                            objectName: "signOutHoldButton"
                            Layout.alignment: Qt.AlignVCenter
                            implicitHeight: 28
                            implicitWidth: Math.max(82, signOutHoldLbl.implicitWidth + 24)
                            readonly property bool hasProgress: accountPill.signOutHoldProgress > 0.005

                            // Pill mask (active only during hold animation -> 0 FBOs at rest)
                            Rectangle {
                                id: signOutPillMask
                                anchors.fill: parent
                                radius: height / 2
                                color: "white"
                                antialiasing: true
                                visible: false
                                layer.enabled: signOutHoldBtn.hasProgress
                                layer.smooth: true
                            }

                            // Masked pill background + left-to-right red hold fill
                            Item {
                                anchors.fill: parent
                                layer.enabled: signOutHoldBtn.hasProgress
                                layer.smooth: true
                                layer.effect: MultiEffect {
                                    autoPaddingEnabled: false
                                    maskEnabled: true
                                    maskSource: signOutPillMask
                                    maskThresholdMin: 0.5
                                    maskSpreadAtMin: 1.0
                                }

                                Rectangle {
                                    anchors.fill: parent
                                    radius: height / 2
                                    antialiasing: true
                                    color: (signOutHoldMA.containsMouse || accountPill.isHoldingSignOut)
                                        ? Qt.rgba(239/255, 68/255, 68/255, appSettings.isEffectiveDark ? 0.22 : 0.14)
                                        : appSettings.secondaryContainer
                                    Behavior on color { ColorAnimation { duration: 140 } }
                                }

                                Rectangle {
                                    id: signOutFillBar
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    width: Math.round(parent.width * accountPill.signOutHoldProgress)
                                    color: "#ef4444"
                                    visible: signOutHoldBtn.hasProgress
                                }
                            }

                            Label {
                                id: signOutHoldLbl
                                anchors.centerIn: parent
                                z: 2
                                text: "Sign Out"
                                font.family: "Rubik"
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                                color: (accountPill.signOutHoldProgress > 0.35)
                                    ? "#ffffff"
                                    : (signOutHoldMA.containsMouse || accountPill.isHoldingSignOut
                                        ? "#ef4444"
                                        : appSettings.onSecondaryContainer)
                                Behavior on color { ColorAnimation { duration: 120 } }
                            }

                            // Crisp border overlay so fill always stays inside the pill outline
                            Rectangle {
                                anchors.fill: parent
                                z: 3
                                radius: height / 2
                                antialiasing: true
                                color: "transparent"
                                border.width: accountPill.isHoldingSignOut ? 1.5 : 0
                                border.color: "#ef4444"
                            }

                            M3ToolTip {
                                visible: (signOutHoldMA.containsMouse && !accountPill.isHoldingSignOut) || accountPill.showHoldHint
                                delay: accountPill.showHoldHint ? 0 : 260
                                text: "Hold to sign out"
                            }

                            MouseArea {
                                id: signOutHoldMA
                                anchors.fill: parent
                                z: 4
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onPressed: {
                                    if (uiController) uiController.setKeyboardNavActive(false)
                                    accountPill.startSignOutHold()
                                }
                                onReleased: accountPill.cancelSignOutHold(true)
                                onCanceled: accountPill.cancelSignOutHold(false)
                                onExited: if (pressed) accountPill.cancelSignOutHold(false)
                            }
                        }
                    }
                }
            }
        }

        // ── Content Area ─────────────────────────────────────────────────────
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Column {
                anchors.centerIn: parent
                spacing: 8
                visible: !root.isSignedIn
                Label {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: root.isEpic ? "Not signed in to Epic" : "Not signed in to GOG"
                    color: appSettings.textColor
                    font.family: "Rubik"
                    font.pixelSize: 18
                    font.weight: Font.Medium
                }
                Label {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "Sign in to view your library."
                    color: appSettings.textSecColor
                    font.pixelSize: 13
                }
            }

            Loader {
                id: storeLoader
                anchors.fill: parent
                active: root.isSignedIn
                visible: active
                source: root.activeStore === "gog"
                    ? Qt.resolvedUrl("GogLibraryView.qml")
                    : Qt.resolvedUrl("EpicLibraryView.qml")
                onLoaded: {
                    if (!item) return
                    item.columnReferenceWidth = Qt.binding(function() { return root.columnReferenceWidth })
                    if ("embeddedInStores" in item) item.embeddedInStores = true
                    if (item.focusSidebarRequested) {
                        item.focusSidebarRequested.connect(function() { root.focusSidebarRequested() })
                    }
                    if (item.focusTopBarRequested) {
                        item.focusTopBarRequested.connect(function() { root.focusTopBar() })
                    }
                    if (root.activeStore === "epic") {
                        item.gameDetailsRequested.connect(function(gameId, epicAppName) {
                            if (!gameId || gameId.length === 0) {
                                root.storeGameRequested("epic", epicAppName)
                            } else {
                                root.gameDetailsRequested(gameId, epicAppName)
                            }
                        })
                    } else {
                        item.gameDetailsRequested.connect(function(gameId) {
                            root.gameDetailsRequested(gameId, "")
                        })
                        if (item.storeGameRequested) {
                            item.storeGameRequested.connect(function(gogId) {
                                root.storeGameRequested("gog", gogId)
                            })
                        }
                    }
                }
            }
        }
    }

    // ── Sign-In Popup (Full Keyboard & Gamepad Nav) ──────────────────────────
    Popup {
        id: signInPopup
        modal: true
        focus: true
        width: Math.min(root.width - 64, 440)
        x: Math.round((root.width - width) / 2)
        y: Math.round((root.height - height) / 2)
        padding: 24
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onClosed: {
            if (root.gogSvc) root.gogSvc.setClipboardWatchActive(false)
            if (uiController && uiController.isKeyboardNavActive) accountPill.forceActiveFocus()
        }

        enter: Transition {
            ParallelAnimation {
                NumberAnimation { property: "opacity"; from: 0.0; to: 1.0; duration: 160 }
                NumberAnimation { property: "scale"; from: 0.90; to: 1.0; duration: 260; easing.type: Easing.OutBack; easing.overshoot: 1.15 }
            }
        }
        exit: Transition {
            ParallelAnimation {
                NumberAnimation { property: "opacity"; from: 1.0; to: 0.0; duration: 120 }
                NumberAnimation { property: "scale"; from: 1.0; to: 0.94; duration: 120 }
            }
        }

        background: Rectangle {
            color: appSettings.surfaceColor
            radius: 20
            border.color: appSettings.borderColor
            border.width: 1
        }

        contentItem: ColumnLayout {
            spacing: 14
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label {
                        text: root.isEpic ? "Sign in to Epic" : "Sign in to GOG"
                        color: appSettings.textColor
                        font.family: "Rubik"
                        font.pixelSize: 18
                        font.weight: Font.Bold
                    }
                    Label {
                        text: "Connect your account to access your library."
                        color: appSettings.textSecColor
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                }
                ToolButton {
                    implicitWidth: 32; implicitHeight: 32
                    focusPolicy: Qt.NoFocus
                    background: Rectangle {
                        radius: 16
                        color: appSettings.surfaceContainerHigh
                        opacity: parent.hovered ? 1.0 : 0.0
                    }
                    contentItem: YIcon {
                        anchors.centerIn: parent
                        size: 16
                        source: "qrc:/tsuki_app/icons/actions/close.svg"
                        color: appSettings.textSecColor
                    }
                    onClicked: signInPopup.close()
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    Layout.fillWidth: true
                    text: root.isEpic ? "1. Sign in to Epic in your browser." : "1. Sign in to GOG in your browser."
                    color: appSettings.textColor
                    font.pixelSize: 13
                    wrapMode: Text.WordWrap
                }
                Label {
                    Layout.fillWidth: true
                    text: root.isEpic
                        ? "2. Copy the authorization code and paste it below."
                        : "2. Copy the redirect URL from the address bar, or paste it below."
                    color: appSettings.textSecColor
                    font.pixelSize: 13
                    wrapMode: Text.WordWrap
                }
            }

            M3Button {
                id: openBrowserBtn
                Layout.fillWidth: true
                text: "Open in Browser"
                iconSymbol: "open_in_new"
                buttonType: "tonal"
                Keys.onDownPressed: (event) => { event.accepted = true; tokenField.forceActiveFocus() }
                Keys.onEscapePressed: (event) => { event.accepted = true; signInPopup.close() }
                onClicked: {
                    if (root.isEpic && root.epicSvc) root.epicSvc.openLoginInBrowser()
                    else if (!root.isEpic && root.gogSvc) root.gogSvc.openLoginInBrowser()
                }
            }

            M3TextField {
                id: tokenField
                twoStageFocus: true
                Layout.fillWidth: true
                placeholderText: root.isEpic ? "Authorization code" : "Redirect URL or code"
                onMoveUp: openBrowserBtn.forceActiveFocus()
                onMoveDown: if (signInSubmitBtn.enabled) signInSubmitBtn.forceActiveFocus()
                onCommit: (val) => {
                    if (val.trim().length > 0 && !root.isSigningIn) {
                        if (root.isEpic && root.epicSvc) root.epicSvc.signInWithAuthCode(val)
                        else if (!root.isEpic && root.gogSvc) root.gogSvc.signInWithAuthCode(val)
                    }
                }
            }

            Rectangle {
                visible: root.currentAuthError.length > 0
                Layout.fillWidth: true
                clip: true
                radius: 10
                color: Qt.rgba(239/255, 68/255, 68/255, 0.14)
                border.color: Qt.rgba(239/255, 68/255, 68/255, 0.4)
                border.width: 1
                implicitHeight: authErrText.implicitHeight + 16
                Label {
                    id: authErrText
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 10
                    text: root.currentAuthError
                    color: "#ef4444"
                    font.pixelSize: 12
                    wrapMode: Text.WrapAnywhere
                }
            }

            M3Button {
                id: signInSubmitBtn
                Layout.fillWidth: true
                text: root.isSigningIn ? "Signing in…" : "Sign In"
                buttonType: "filled"
                enabled: tokenField.text.trim().length > 0 && !root.isSigningIn
                opacity: enabled ? 1.0 : 0.5
                Keys.onUpPressed: (event) => { event.accepted = true; tokenField.forceActiveFocus() }
                Keys.onEscapePressed: (event) => { event.accepted = true; signInPopup.close() }
                onClicked: {
                    if (root.isEpic && root.epicSvc) root.epicSvc.signInWithAuthCode(tokenField.text)
                    else if (!root.isEpic && root.gogSvc) root.gogSvc.signInWithAuthCode(tokenField.text)
                }
            }
        }
    }
}
