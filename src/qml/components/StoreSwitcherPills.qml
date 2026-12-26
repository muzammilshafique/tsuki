import QtQuick
import QtQuick.Controls

Rectangle {
    id: root
    property string activeStore: "epic" // "epic" or "gog"
    signal storeSelected(string storeId)
    signal moveLeftRequested()
    signal moveRightRequested()
    signal moveDownRequested()
    signal backRequested()

    readonly property bool kbFocused: root.activeFocus && Boolean(uiController && uiController.isKeyboardNavActive)

    focus: true
    implicitHeight: 40
    implicitWidth: pillRow.implicitWidth + 8
    radius: height / 2
    color: appSettings.surfaceContainerHigh
    border.color: root.kbFocused ? appSettings.accentColor : appSettings.borderColor
    border.width: root.kbFocused ? 2 : 1
    Behavior on border.color { ColorAnimation { duration: 140 } }

    Keys.onLeftPressed: (event) => {
        event.accepted = true
        root.moveLeftRequested()
    }
    Keys.onRightPressed: (event) => {
        event.accepted = true
        root.moveRightRequested()
    }
    Keys.onDownPressed: (event) => {
        event.accepted = true
        root.moveDownRequested()
    }
    Keys.onReturnPressed: (event) => {
        event.accepted = true
        root.storeSelected(root.activeStore === "epic" ? "gog" : "epic")
    }
    Keys.onEnterPressed: (event) => {
        event.accepted = true
        root.storeSelected(root.activeStore === "epic" ? "gog" : "epic")
    }
    Keys.onSpacePressed: (event) => {
        event.accepted = true
        root.storeSelected(root.activeStore === "epic" ? "gog" : "epic")
    }
    Keys.onEscapePressed: (event) => { event.accepted = true; root.backRequested() }
    Keys.onBackPressed: (event) => { event.accepted = true; root.backRequested() }
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_Backspace) {
            event.accepted = true
            root.backRequested()
        }
    }

    // Bouncy sliding active pill indicator
    Rectangle {
        id: slider
        y: 4
        height: parent.height - 8
        radius: height / 2
        color: appSettings.accentColor
        x: root.activeStore === "gog" ? (gogBtn.x + 4) : (epicBtn.x + 4)
        width: root.activeStore === "gog" ? gogBtn.width : epicBtn.width

        Behavior on x {
            SpringAnimation { spring: 4.8; damping: 0.28; epsilon: 0.2 }
        }
        Behavior on width {
            SpringAnimation { spring: 4.8; damping: 0.28; epsilon: 0.2 }
        }
    }

    Row {
        id: pillRow
        anchors.centerIn: parent
        spacing: 2

        Item {
            id: epicBtn
            width: Math.max(68, epicLabel.implicitWidth + 28)
            height: root.height - 8

            Label {
                id: epicLabel
                anchors.centerIn: parent
                text: "Epic"
                font.family: "Rubik"
                font.pixelSize: 13
                font.weight: root.activeStore === "epic" ? Font.DemiBold : Font.Medium
                color: root.activeStore === "epic"
                    ? appSettings.onPrimary
                    : (epicMA.containsMouse ? appSettings.textColor : appSettings.textSecColor)
                Behavior on color { ColorAnimation { duration: 140 } }
            }

            MouseArea {
                id: epicMA
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (uiController) uiController.setKeyboardNavActive(false)
                    if (root.activeStore !== "epic") root.storeSelected("epic")
                }
            }
        }

        Item {
            id: gogBtn
            width: Math.max(68, gogLabel.implicitWidth + 28)
            height: root.height - 8

            Label {
                id: gogLabel
                anchors.centerIn: parent
                text: "GOG"
                font.family: "Rubik"
                font.pixelSize: 13
                font.weight: root.activeStore === "gog" ? Font.DemiBold : Font.Medium
                color: root.activeStore === "gog"
                    ? appSettings.onPrimary
                    : (gogMA.containsMouse ? appSettings.textColor : appSettings.textSecColor)
                Behavior on color { ColorAnimation { duration: 140 } }
            }

            MouseArea {
                id: gogMA
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (uiController) uiController.setKeyboardNavActive(false)
                    if (root.activeStore !== "gog") root.storeSelected("gog")
                }
            }
        }
    }
}
