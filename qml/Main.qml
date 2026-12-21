import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: win
    visible: false
    width: 1280
    height: 800
    minimumWidth: 900
    minimumHeight: 560
    title: "Shammy"
    color: Theme.bg

    palette.window: Theme.bg
    palette.windowText: Theme.text
    palette.base: Theme.panel
    palette.text: Theme.text
    palette.button: Theme.panel
    palette.buttonText: Theme.text
    palette.highlight: Theme.selected
    palette.highlightedText: Theme.text
    palette.placeholderText: Theme.muted
    palette.mid: Theme.border
    palette.dark: Theme.text
    palette.light: Theme.hover

    Binding { target: Theme; property: "dark"; value: settings.darkTheme }

    Shortcut { sequences: ["Ctrl+N"]; onActivated: { chat.newChat(); projects.showChat() } }
    Shortcut { sequences: ["Ctrl+Shift+N"]; onActivated: { chat.newPrivateChat(); projects.showChat() } }
    Shortcut { sequences: ["Ctrl+,"]; onActivated: settingsSheet.open() }
    Shortcut {
        sequences: ["Esc"]
        onActivated: {
            if (chat.streaming || chat.imageUpscaleRunning)
                chat.stop()
            else if (settingsSheet.opened)
                settingsSheet.close()
            else if (projects.pane === "project")
                projects.openOverview()
            else if (projects.pane === "overview")
                projects.goHome()
        }
    }

    SplitView {
        anchors.fill: parent
        orientation: Qt.Horizontal
        handle: Rectangle {
            implicitWidth: 1
            color: Theme.hairline
        }

        Sidebar {
            SplitView.preferredWidth: Theme.sidebarWidth
            SplitView.minimumWidth: 200
            SplitView.maximumWidth: 360
            onSettingsRequested: settingsSheet.open()
        }

        Item {
            SplitView.fillWidth: true

            DropArea {
                id: chatDrop
                anchors.fill: parent
                // NB: don't gate this with `enabled` — DropArea is an Item, and
                // enabled:false disables mouse input for the whole subtree (the
                // StackLayout), making the projects/overview panes unclickable.
                // Gate the drop handling by pane instead.
                keys: ["text/uri-list"]
                onDropped: function(drop) {
                    if (projects.pane !== "chat" || !drop.hasUrls)
                        return
                    for (let i = 0; i < drop.urls.length; ++i)
                        chat.attachFile(drop.urls[i])
                    drop.acceptProposedAction()
                }

            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 52
                    ComboBox {
                        id: modelBox
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 16
                        // As wide as the name (its padding holds the arrow), up to half the
                        // header; a longer name is shortened in the middle, keeping the
                        // server and the quantization tag.
                        leftPadding: 0
                        rightPadding: 0
                        implicitWidth: Math.min(Math.max(360, parent.width * 0.5), modelLabel.implicitWidth)
                        width: implicitWidth
                        model: settings.pickerModels
                        textRole: "label"
                        currentIndex: settings.currentPickerIndex
                        displayText: {
                            if (!settings.currentModel.length)
                                return "Select model"
                            return settings.currentPickerLabel.length
                                ? settings.currentPickerLabel : settings.currentModel
                        }
                        onActivated: settings.selectPickerIndex(currentIndex)
                        Connections {
                            target: settings
                            function onCurrentModelIndexChanged() {
                                if (modelBox.currentIndex !== settings.currentPickerIndex)
                                    modelBox.currentIndex = settings.currentPickerIndex
                            }
                        }
                        background: Rectangle {
                            implicitHeight: 32
                            color: modelBox.hovered || modelBox.down ? Theme.hover : "transparent"
                            radius: 8
                        }
                        contentItem: Text {
                            id: modelLabel
                            text: modelBox.displayText
                            color: Theme.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideMiddle
                            leftPadding: 10
                            rightPadding: 22
                        }
                        indicator: Text {
                            text: "▾"
                            color: Theme.text
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            font.pixelSize: 12
                        }
                        // The list opens below, in the theme of Shammy's other menus, and
                        // wider than the closed control so that long names fit.
                        delegate: ItemDelegate {
                            id: modelItem
                            required property int index
                            required property string label
                            width: modelBox.popup.availableWidth
                            implicitHeight: 34
                            highlighted: modelBox.highlightedIndex === index
                            contentItem: Text {
                                text: modelItem.label
                                color: Theme.text
                                font.pixelSize: 13
                                font.weight: modelItem.index === modelBox.currentIndex ? Font.DemiBold : Font.Normal
                                elide: Text.ElideMiddle
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: 4
                            }
                            background: Rectangle {
                                radius: 8
                                color: modelItem.highlighted || modelItem.hovered ? Theme.hover : "transparent"
                            }
                        }
                        popup: Popup {
                            y: modelBox.height + 4
                            width: Math.max(modelBox.width, Math.min(560, modelBox.parent.width - 2 * modelBox.x))
                            implicitHeight: Math.min(contentItem.implicitHeight + 2 * padding, 420)
                            padding: 6
                            contentItem: ListView {
                                clip: true
                                implicitHeight: contentHeight
                                model: modelBox.popup.visible ? modelBox.delegateModel : null
                                currentIndex: modelBox.highlightedIndex
                                ScrollIndicator.vertical: ScrollIndicator {}
                            }
                            background: Rectangle {
                                color: Theme.sidebar
                                radius: 12
                                border.color: Theme.border
                                border.width: 1
                            }
                        }
                    }
                    Item {
                        id: privateTag
                        visible: chat.privateSession
                        width: visible ? privPill.width : 0
                        height: 22
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: modelBox.right
                        anchors.leftMargin: visible ? 12 : 0
                        Rectangle {
                            id: privPill
                            width: privLab.implicitWidth + 16
                            height: 22
                            radius: 11
                            color: Theme.privacy
                            Text {
                                id: privLab
                                anchors.centerIn: parent
                                text: "Private"
                                color: Theme.privacyFg
                                font.pixelSize: 12
                            }
                        }
                    }
                    // Current project context. Mutually exclusive with the
                    // Private pill (private chats are never in a project), so it
                    // shares the same slot beside the model picker. On the chat
                    // pane it reflects the open chat's project; on the project
                    // workspace it reflects the project being viewed.
                    Item {
                        id: projectTag
                        readonly property string ctxProject: projects.pane === "chat"
                            ? chat.conversationProjectName : projects.currentProjectName
                        visible: ctxProject.length > 0
                        width: visible ? projPill.width : 0
                        height: 22
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: privateTag.right
                        anchors.leftMargin: visible ? 12 : 0
                        Rectangle {
                            id: projPill
                            width: projLab.width + 20
                            height: 22
                            radius: 11
                            color: Theme.selected
                            border.color: Theme.border
                            border.width: 1
                            Text {
                                id: projLab
                                anchors.centerIn: parent
                                text: projectTag.ctxProject
                                color: Theme.text
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                width: Math.min(implicitWidth, 200)
                            }
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: projectTag.right
                        anchors.leftMargin: 12
                        visible: settings.loadingModels
                        text: "loading models…"
                        color: Theme.muted
                        font.pixelSize: 12
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: tpsLab.left
                        anchors.rightMargin: 10
                        visible: chat.compacting
                        text: ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"][compactSpin]
                        color: Theme.warning
                        font.pixelSize: 13
                        font.family: Theme.mono
                        property int compactSpin: 0
                        Timer {
                            interval: 80
                            running: chat.compacting
                            repeat: true
                            onTriggered: parent.compactSpin = (parent.compactSpin + 1) % 10
                        }
                    }
                    Text {
                        // The server is running a smaller context than the one set here.
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: tpsLab.left
                        anchors.rightMargin: 32
                        visible: text !== ""
                        text: settings.contextWarningLabel
                        color: Theme.warning
                        font.pixelSize: 12
                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -6
                            cursorShape: Qt.PointingHandCursor
                            onClicked: settingsSheet.open()
                        }
                    }
                    Text {
                        id: tpsLab
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: usageLab.left
                        anchors.rightMargin: text.length > 0 ? 10 : 0
                        width: text.length > 0 ? implicitWidth : 0
                        visible: text.length > 0
                        text: chat.tokensPerSecondLabel
                        color: Theme.muted
                        font.pixelSize: 12
                        font.family: Theme.mono
                    }
                    Text {
                        id: usageLab
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: backendLab.left
                        anchors.rightMargin: 16
                        text: chat.compacting ? "compacting…" : chat.contextUsageLabel
                        color: {
                            if (chat.compacting)
                                return Theme.warning
                            const lim = settings.contextSize
                            if (lim > 0 && chat.contextUsed > lim * 0.9)
                                return Theme.danger
                            if (lim > 0 && chat.contextUsed > lim * 0.75)
                                return Theme.text
                            return Theme.muted
                        }
                        font.pixelSize: 12
                        font.family: Theme.mono
                    }
                    Text {
                        id: backendLab
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 20
                        text: settings.currentBackendName
                        color: Theme.muted
                        font.pixelSize: 12
                    }
                }

                StackLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    currentIndex: projects.pane === "overview" ? 1 : (projects.pane === "project" ? 2 : 0)

                    ChatView { }

                    ProjectsOverview { }

                    ProjectWorkspace { }
                }

                Text {
                    visible: projects.pane === "chat" && chat.compactStatus.length > 0
                    text: chat.compactStatus
                    color: chat.compacting ? Theme.warning : Theme.muted
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    Layout.bottomMargin: 4
                    horizontalAlignment: Text.AlignHCenter
                    font.pixelSize: 13
                }

                Text {
                    visible: projects.pane === "chat" && chat.errorBanner.length > 0
                    text: chat.errorBanner
                    color: Theme.danger
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    Layout.bottomMargin: 8
                    horizontalAlignment: Text.AlignHCenter
                    font.pixelSize: 13
                }

                Item {
                    visible: projects.pane === "chat"
                    Layout.fillWidth: true
                    Layout.preferredHeight: visible ? composer.height + 20 : 0
                    Composer {
                        id: composer
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 12
                        width: Math.min(Theme.chatMaxWidth, parent.width - 32)
                        onSettingsRequested: settingsSheet.open()
                    }
                }
            }

            Rectangle {
                anchors.fill: parent
                visible: projects.pane === "chat" && (chat.fileDropHover || chatDrop.containsDrag)
                enabled: false
                z: 30
                color: Theme.bg
                opacity: 0.72
            }
            Rectangle {
                visible: projects.pane === "chat" && (chat.fileDropHover || chatDrop.containsDrag)
                enabled: false
                z: 31
                anchors.centerIn: parent
                width: Math.min(Theme.chatMaxWidth, parent.width - 48)
                height: dropHint.implicitHeight + 32
                radius: Theme.radiusLg
                color: Theme.panel
                border.color: Theme.border
                border.width: 1
                Text {
                    id: dropHint
                    anchors.centerIn: parent
                    text: "Drop files to attach"
                    color: Theme.text
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }
            }
            } // DropArea
        }

        ArtifactPane {
            // Only alongside the chat view — navigating to projects/overview
            // should not leave the preview pane hanging on the right.
            visible: projects.pane === "chat" && settings.enableArtifacts
                && chat.artifactPaneOpen && chat.artifacts.rowCount() > 0
            SplitView.preferredWidth: Theme.artifactWidth
            SplitView.minimumWidth: 280
            SplitView.fillWidth: false
        }
    }

    SettingsSheet { id: settingsSheet }
    PermissionDialog {}
    BackendSuggestDialog {}
}
