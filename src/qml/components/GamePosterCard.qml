import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Effects

// Shared Yoru/M3 Poster Card matching MediaGrid.qml exactly.
// Used by GogLibraryView (and reusable across MediaGrid/EpicLibraryView) so
// blur-on-hover, vignettes, borders, badges, metadata, and glassmorphic context menu stay 100% unified.
Item {
    id: cell

    property string title: ""
    property string subtitle: "" // e.g. year/playtime or "Linux · Windows"
    property url coverPath: ""
    property int coverSourceWidth: 256
    property int coverSourceHeight: 384
    property string tagText: ""
    property color tagColor: appSettings.accentColor
    property string secondaryTagText: ""
    property color secondaryTagColor: appSettings.tagColorSteamProton
    property bool showUpdateBadge: false
    property bool showDownloadedBadge: false
    property string statusBadgeText: ""
    property color statusBadgeColor: appSettings.accentColor
    property color statusBadgeTextColor: appSettings.onPrimary
    property bool isTvFocused: false
    property bool isMenuOpen: false
    property int menuFocusedIndex: 0
    property bool showCenterPlayOnHover: false

    function openMenu() {
        menuFocusedIndex = 0
        isMenuOpen = true
    }
    function toggleMenu() {
        if (isMenuOpen) isMenuOpen = false
        else openMenu()
    }
    function navigateMenuUp() {
        if (!menuActions || menuActions.length === 0) return
        menuFocusedIndex = (menuFocusedIndex - 1 + menuActions.length) % menuActions.length
    }
    function navigateMenuDown() {
        if (!menuActions || menuActions.length === 0) return
        menuFocusedIndex = (menuFocusedIndex + 1) % menuActions.length
    }
    function triggerMenuAction() {
        if (!menuActions || menuFocusedIndex < 0 || menuFocusedIndex >= menuActions.length) return
        const aid = menuActions[menuFocusedIndex].id
        isMenuOpen = false
        menuActionTriggered(aid)
    }

    onIsMenuOpenChanged: if (!isMenuOpen) menuFocusedIndex = 0
    property string centerHoverIcon: "qrc:/tsuki_app/icons/actions/play.svg"
    property string hoverActionPrompt: "Click to view"
    property string placeholderIcon: "qrc:/tsuki_app/icons/nav/controller.svg"
    property var menuActions: [] // [{ id, label, icon, symbol, accent }]

    signal clicked()
    signal menuActionTriggered(string actionId)
    signal coverError()

    readonly property bool isDark: appSettings.isEffectiveDark
    readonly property int cardRadius: appSettings.cardRadius
    readonly property bool hasTitleBelow: appSettings.titleVisibility === 0
    readonly property bool hasTagAboveTitle: hasTitleBelow && appSettings.tagPosition === 1
    readonly property bool hasTagBelowTitle: hasTitleBelow && appSettings.tagPosition === 0
    readonly property int metaHeight: hasTitleBelow ? ((hasTagAboveTitle || hasTagBelowTitle) ? 52 : 32) : 0
    readonly property bool isMouseActive: (!uiController || !uiController.isKeyboardNavActive) && hoverMouse.containsMouse
    readonly property bool isHoveredOrFocused: cell.isTvFocused || cell.isMouseActive
    readonly property bool isCardBlurred: cell.isMenuOpen || (appSettings.titleVisibility === 1 && cell.isHoveredOrFocused)

    z: cell.isTvFocused ? 50 : ((cell.isMouseActive || cell.isMenuOpen) ? 20 : 1)

    Item {
        id: tile
        anchors.fill: parent
        anchors.margins: 8

        scale: cell.isTvFocused ? 1.06 : ((cell.isMouseActive || cell.isMenuOpen) ? 1.03 : 1.0)
        Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

        HoverHandler {
            enabled: !uiController || !uiController.isKeyboardNavActive
            onHoveredChanged: {
                if (!hovered && (!uiController || !uiController.isKeyboardNavActive)) {
                    cell.isMenuOpen = false
                }
            }
        }

        // Solid rounded background base
        Rectangle {
            anchors.fill: parent
            radius: cell.cardRadius
            color: appSettings.surfaceColor
            antialiasing: true
        }

        // Squircle mask (FBO active only while blurring)
        Rectangle {
            id: cardMask
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, cell.cardRadius - 1)
            color: "white"
            antialiasing: true
            visible: false
            layer.enabled: cardContent.needsBlurLayer
            layer.smooth: true
        }

        // Card content (0 FBOs at rest; MultiEffect blur activates on hover when titleVisibility === 1 or menu open)
        Item {
            id: cardContent
            anchors.fill: parent
            anchors.margins: 1
            property real blurAmount: cell.isCardBlurred ? 1.0 : 0.0
            property real blurBrightness: cell.isMenuOpen ? -0.22 : (cell.isCardBlurred ? -0.28 : 0.0)
            Behavior on blurAmount { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            Behavior on blurBrightness { NumberAnimation { duration: 180 } }
            readonly property bool needsBlurLayer: cell.isCardBlurred || blurAmount > 0.01

            layer.enabled: needsBlurLayer
            layer.smooth: true
            layer.effect: MultiEffect {
                autoPaddingEnabled: false
                maskEnabled: true
                maskSource: cardMask
                maskThresholdMin: 0.5
                maskSpreadAtMin: 1.0
                blurEnabled: true
                blur: cardContent.blurAmount
                blurMax: 32
                saturation: 0.0
                brightness: cardContent.blurBrightness
            }

            Rectangle {
                anchors.fill: parent
                radius: Math.max(0, cell.cardRadius - 1)
                color: appSettings.surfaceColor
                antialiasing: true
            }

            // Below-card metadata
            Item {
                id: metadataArea
                visible: cell.metaHeight > 0
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: cell.metaHeight

                Rectangle {
                    anchors { top: parent.top; left: parent.left; right: parent.right }
                    height: 1
                    color: cell.isDark ? Qt.rgba(1, 1, 1, 0.06) : Qt.rgba(0, 0, 0, 0.06)
                }

                ColumnLayout {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 4

                    // Tag Above Title
                    RowLayout {
                        visible: cell.hasTagAboveTitle && cell.tagText.length > 0
                        Layout.fillWidth: true
                        Rectangle {
                            width: tagTopLbl.implicitWidth + 8; height: 18; radius: 4
                            color: Qt.rgba(cell.tagColor.r, cell.tagColor.g, cell.tagColor.b, 0.18)
                            Label {
                                id: tagTopLbl; anchors.centerIn: parent
                                text: cell.tagText
                                color: cell.tagColor
                                font { pixelSize: 10; weight: Font.Medium; letterSpacing: 0.5 }
                                renderType: Text.QtRendering
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }

                    // Title + Subtitle
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Label {
                            text: cell.title
                            color: appSettings.textColor
                            font { pixelSize: 15; weight: Font.Normal; letterSpacing: 0.1 }
                            renderType: Text.QtRendering
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            Layout.fillWidth: true
                        }
                        Label {
                            text: cell.subtitle ? ("(" + cell.subtitle + ")") : ""
                            color: appSettings.textSecColor
                            font.pixelSize: 12
                            visible: appSettings.showYear && cell.subtitle.length > 0
                        }
                    }

                    // Tag Below Title
                    RowLayout {
                        visible: cell.hasTagBelowTitle && cell.tagText.length > 0
                        Layout.fillWidth: true
                        Rectangle {
                            width: tagBotLbl.implicitWidth + 8; height: 18; radius: 4
                            color: Qt.rgba(cell.tagColor.r, cell.tagColor.g, cell.tagColor.b, 0.18)
                            Label {
                                id: tagBotLbl; anchors.centerIn: parent
                                text: cell.tagText
                                color: cell.tagColor
                                font { pixelSize: 10; weight: Font.Medium; letterSpacing: 0.5 }
                                renderType: Text.QtRendering
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }

            // Cover Area
            Item {
                anchors { left: parent.left; right: parent.right; top: parent.top }
                anchors.bottom: metadataArea.visible ? metadataArea.top : parent.bottom

                RoundedCover {
                    id: coverImg
                    anchors.fill: parent
                    source: cell.coverPath
                    sourceWidth: cell.coverSourceWidth
                    sourceHeight: cell.coverSourceHeight
                    topRadius: Math.max(0, cell.cardRadius - 1)
                    bottomRadius: cell.metaHeight > 0 ? 0 : Math.max(0, cell.cardRadius - 1)
                    fadeDuration: 180
                    placeholderColor: appSettings.surfaceAltColor
                    topVignetteAlpha: (appSettings.titleVisibility === 1 && !cell.isCardBlurred) ? 0.55 : 0.0
                    topVignetteHeight: 48
                    bottomVignetteAlpha: (appSettings.titleVisibility === 1 && !cell.isCardBlurred)
                        ? 0.55
                        : (cell.metaHeight > 0 ? 0.30 : 0.0)
                    bottomVignetteHeight: (appSettings.titleVisibility === 1 && !cell.isCardBlurred) ? 48 : 36
                    darkenAlpha: (appSettings.titleVisibility === 1 && cell.isHoveredOrFocused && !cell.isMenuOpen)
                        ? 0.46
                        : ((appSettings.titleVisibility !== 1 && !cell.isMenuOpen && cell.isMouseActive) ? 0.08 : 0.0)
                    Behavior on darkenAlpha { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                    onStatusChanged: if (status === Image.Error) cell.coverError()
                }

                // Subtle placeholder icon when no poster is loaded (never overlapping title text!)
                YIcon {
                    anchors.centerIn: parent
                    size: 44
                    source: cell.placeholderIcon
                    color: appSettings.textTerColor
                    opacity: 0.30
                    visible: (cell.coverPath.toString().length === 0 || coverImg.status === Image.Loading || coverImg.status === Image.Error)
                             && !(appSettings.titleVisibility === 1 && cell.isHoveredOrFocused)
                }
            }
        }

        // Top-Left Floating Tag Badge(s) (when tagPosition === 2)
        Row {
            visible: appSettings.tagPosition === 2 && cell.tagText.length > 0 && !cell.isMenuOpen
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.margins: 8
            spacing: 5
            z: 12

            Rectangle {
                height: 22
                radius: 4
                width: onPosterTagLbl.implicitWidth + 10
                color: cell.isHoveredOrFocused ? appSettings.accentColor : Qt.rgba(0, 0, 0, 0.75)
                border.color: cell.isHoveredOrFocused ? appSettings.accentColor : Qt.rgba(cell.tagColor.r, cell.tagColor.g, cell.tagColor.b, 0.45)
                border.width: 1
                Behavior on color { ColorAnimation { duration: 160 } }

                Label {
                    id: onPosterTagLbl
                    anchors.centerIn: parent
                    text: cell.tagText
                    color: cell.isHoveredOrFocused ? appSettings.onPrimary : cell.tagColor
                    font { pixelSize: 10; weight: Font.Medium; letterSpacing: 0.5 }
                    renderType: Text.QtRendering
                }
            }

            Rectangle {
                visible: cell.secondaryTagText.length > 0
                height: 22
                radius: 4
                width: onPosterTag2Lbl.implicitWidth + 10
                color: Qt.rgba(0, 0, 0, 0.75)
                border.color: Qt.rgba(cell.secondaryTagColor.r, cell.secondaryTagColor.g, cell.secondaryTagColor.b, 0.45)
                border.width: 1

                Label {
                    id: onPosterTag2Lbl
                    anchors.centerIn: parent
                    text: cell.secondaryTagText
                    color: cell.secondaryTagColor
                    font { pixelSize: 10; weight: Font.Medium; letterSpacing: 0.5 }
                    renderType: Text.QtRendering
                }
            }
        }

        // Top-Right Persistent Badges (exact MediaGrid.qml pill style!)
        Row {
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 8
            spacing: 5
            z: 14
            visible: !cell.isMenuOpen

            Rectangle {
                visible: cell.showUpdateBadge
                height: 22
                width: updLbl.implicitWidth + 12
                radius: 11
                color: "#f59e0b"
                Label {
                    id: updLbl; anchors.centerIn: parent
                    text: "UPDATE"
                    color: "#0f0f11"
                    font.pixelSize: 9
                    font.weight: Font.Bold
                    font.letterSpacing: 0.4
                }
            }

            Rectangle {
                visible: cell.showDownloadedBadge && !cell.showUpdateBadge
                height: 22
                width: dlLbl.implicitWidth + 12
                radius: 11
                color: Qt.rgba(0, 0, 0, 0.78)
                border.color: Qt.rgba(1, 1, 1, 0.28)
                border.width: 1
                Label {
                    id: dlLbl; anchors.centerIn: parent
                    text: "DOWNLOADED"
                    color: "#ffffff"
                    font.pixelSize: 9
                    font.weight: Font.Bold
                    font.letterSpacing: 0.4
                }
            }

            Rectangle {
                visible: cell.statusBadgeText.length > 0
                height: 22
                width: stLbl.implicitWidth + 12
                radius: 11
                color: cell.statusBadgeColor
                Label {
                    id: stLbl; anchors.centerIn: parent
                    text: cell.statusBadgeText
                    color: cell.statusBadgeTextColor
                    font.pixelSize: 9
                    font.weight: Font.Bold
                    font.letterSpacing: 0.4
                }
            }
        }

        // Centered Hover Title Overlay (when titleVisibility === 1, over real MultiEffect blur!)
        Item {
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            anchors.topMargin: 24
            anchors.bottomMargin: 28
            z: 12
            opacity: (appSettings.titleVisibility === 1 && cell.isHoveredOrFocused && !cell.isMenuOpen) ? 1.0 : 0.0
            visible: opacity > 0.01
            Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

            ColumnLayout {
                anchors.centerIn: parent
                width: parent.width
                spacing: 6

                Label {
                    Layout.fillWidth: true
                    text: cell.title
                    color: "#ffffff"
                    font { pixelSize: 16; weight: Font.Normal }
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    lineHeight: 1.2
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    renderType: Text.QtRendering
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    visible: cell.subtitle.length > 0
                    text: cell.subtitle
                    color: Qt.rgba(1, 1, 1, 0.78)
                    font.pixelSize: 12
                    renderType: Text.QtRendering
                }
            }
        }

        // Bottom Action Prompt on Hover (when titleVisibility === 1)
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 12
            z: 12
            text: cell.hoverActionPrompt
            color: appSettings.accentColor
            font.pixelSize: 12
            opacity: (appSettings.titleVisibility === 1 && cell.isHoveredOrFocused && !cell.isMenuOpen) ? 1.0 : 0.0
            visible: opacity > 0.01
            Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
        }

        // Center quick action button (only when titleVisibility !== 1 and explicitly opted in)
        Rectangle {
            visible: cell.showCenterPlayOnHover && appSettings.titleVisibility !== 1 && cell.isHoveredOrFocused && !cell.isMenuOpen
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -cell.metaHeight / 2
            width: 48; height: 48; radius: 24
            color: appSettings.accentColor
            z: 13
            YIcon {
                anchors.centerIn: parent
                size: 20
                source: cell.centerHoverIcon
                color: appSettings.onPrimary
            }
        }

        // MouseArea
        MouseArea {
            id: hoverMouse
            anchors.fill: parent
            hoverEnabled: !uiController || !uiController.isKeyboardNavActive
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.PointingHandCursor
            enabled: !cell.isMenuOpen
            onPressed: if (uiController) uiController.setKeyboardNavActive(false)
            onClicked: (mouse) => {
                if (mouse.button === Qt.RightButton) {
                    if (cell.menuActions && cell.menuActions.length > 0) cell.isMenuOpen = true
                } else {
                    cell.clicked()
                }
            }
        }

        // Lazy-loaded Glassmorphic Action Menu (exact MediaGrid.qml pill style!)
        Loader {
            anchors.fill: cardContent
            z: 20
            property real menuOpacity: cell.isMenuOpen ? 1.0 : 0.0
            Behavior on menuOpacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            active: cell.isMenuOpen || menuOpacity > 0.01
            sourceComponent: Rectangle {
                radius: Math.max(0, cell.cardRadius - 1)
                color: Qt.rgba(0, 0, 0, 0.45)
                opacity: parent ? parent.menuOpacity : 0.0
                clip: true

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: cell.isMenuOpen = false
                }

                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 24, 150)
                    spacing: 8
                    Repeater {
                        model: cell.menuActions
                        delegate: Rectangle {
                            id: ctxBtn
                            required property int index
                            required property var modelData
                            readonly property bool isDanger: modelData.accent === "danger"
                            readonly property bool isKbBtn: Boolean(uiController && uiController.isKeyboardNavActive) && cell.isMenuOpen && cell.menuFocusedIndex === index
                            readonly property bool isActive: ((!uiController || !uiController.isKeyboardNavActive) && ctxMA.containsMouse) || isKbBtn
                            Layout.fillWidth: true
                            height: 38
                            radius: 19
                            color: isActive ? (isDanger ? "#ef4444" : appSettings.accentColor) : Qt.rgba(0.15, 0.15, 0.18, 0.88)
                            border.color: isKbBtn ? "#ffffff" : Qt.rgba(1, 1, 1, 0.15)
                            border.width: isKbBtn ? 2 : 1
                            scale: ctxMA.pressed ? 0.96 : (isActive ? 1.04 : 1.0)
                            Behavior on scale { NumberAnimation { duration: 100 } }
                            Behavior on color { ColorAnimation { duration: 120 } }

                            RowLayout {
                                anchors.centerIn: parent
                                spacing: 8
                                YIcon {
                                    size: 17
                                    source: ctxBtn.modelData.icon || ""
                                    symbol: ctxBtn.modelData.symbol || ""
                                    color: ctxBtn.isActive ? (ctxBtn.isDanger ? "#ffffff" : appSettings.onPrimary) : (ctxBtn.isDanger ? "#ef4444" : "#ffffff")
                                }
                                Label {
                                    text: ctxBtn.modelData.label || ""
                                    color: ctxBtn.isActive ? (ctxBtn.isDanger ? "#ffffff" : appSettings.onPrimary) : "#ffffff"
                                    font.pixelSize: 14
                                    renderType: Text.QtRendering
                                }
                            }
                            MouseArea {
                                id: ctxMA
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    cell.isMenuOpen = false
                                    cell.menuActionTriggered(ctxBtn.modelData.id)
                                }
                            }
                        }
                    }
                }
            }
        }

        // Squircle border
        Rectangle {
            anchors.fill: parent
            color: "transparent"
            radius: cell.cardRadius
            antialiasing: true
            border.color: (cell.isTvFocused || cell.isMouseActive || cell.isMenuOpen)
                ? appSettings.accentColor
                : appSettings.borderColor
            border.width: cell.isTvFocused ? 3.0 : ((cell.isMouseActive || cell.isMenuOpen) ? 2.5 : 1.5)
            z: 15
            Behavior on border.color { ColorAnimation { duration: 160 } }
            Behavior on border.width { NumberAnimation { duration: 160 } }
        }
    }
}
