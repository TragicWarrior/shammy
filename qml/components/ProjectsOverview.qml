import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 28
        spacing: 18

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Rectangle {
                Layout.preferredWidth: overviewHomeLab.implicitWidth + 16
                Layout.preferredHeight: 28
                Layout.alignment: Qt.AlignVCenter
                radius: 8
                color: overviewHomeHover.containsMouse ? Theme.hover : Theme.panel
                border.color: Theme.border
                Text {
                    id: overviewHomeLab
                    anchors.centerIn: parent
                    text: "←  Chats"
                    color: Theme.text
                    font.pixelSize: 12
                }
                MouseArea {
                    id: overviewHomeHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: projects.goHome()
                }
            }
            Text {
                text: "Projects"
                color: Theme.text
                font.pixelSize: 28
                font.weight: Font.DemiBold
            }
            Item { Layout.fillWidth: true }
            Rectangle {
                width: importLab.implicitWidth + 28
                height: 34
                radius: 8
                color: importHover.containsMouse ? Theme.hover : Theme.panel
                border.color: Theme.border
                Text {
                    id: importLab
                    anchors.centerIn: parent
                    text: "Import from Claude"
                    color: Theme.text
                    font.pixelSize: 13
                }
                MouseArea {
                    id: importHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        claudeImport.refresh()
                        importDlg.open()
                    }
                }
            }
            Rectangle {
                width: newLab.implicitWidth + 28
                height: 34
                radius: 8
                color: Theme.text
                Text {
                    id: newLab
                    anchors.centerIn: parent
                    text: "New project"
                    color: Theme.bg
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: createDlg.open()
                }
            }
        }

        GridView {
            id: grid
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            cellWidth: Math.max(280, width / Math.max(1, Math.floor(width / 320)))
            cellHeight: 118
            model: projects.projects
            delegate: Item {
                width: grid.cellWidth
                height: grid.cellHeight
                required property string projectId
                required property string name
                required property string description
                required property var updatedAt
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 8
                    radius: 14
                    color: cardHover.containsMouse ? Theme.hover : Theme.panel
                    border.color: Theme.border
                    border.width: 1
                    Column {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 16
                        anchors.rightMargin: 16
                        spacing: 6
                        Text {
                            width: parent.width
                            text: name
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            visible: description.length > 0
                            text: description
                            color: Theme.muted
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                        Text {
                            text: projects.formatUpdated(updatedAt)
                            color: Theme.muted
                            font.pixelSize: 12
                        }
                    }
                    MouseArea {
                        id: cardHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: projects.openProject(projectId)
                    }
                }
            }
        }

        Text {
            visible: grid.count === 0
            Layout.alignment: Qt.AlignHCenter
            text: "No projects yet. Create one to keep instructions and files with a set of chats."
            color: Theme.muted
            font.pixelSize: 14
        }
    }

    Popup {
        id: createDlg
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 420
        padding: 20
        background: Rectangle {
            color: Theme.bg
            radius: 16
            border.color: Theme.border
        }
        ColumnLayout {
            width: parent.width
            spacing: 10
            Text {
                text: "New project"
                color: Theme.text
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }
            TextField {
                id: nameField
                Layout.fillWidth: true
                placeholderText: "Name"
                color: Theme.text
                background: Rectangle { color: Theme.panel; radius: 8 }
            }
            TextArea {
                id: descField
                Layout.fillWidth: true
                Layout.preferredHeight: 72
                placeholderText: "Description (optional)"
                wrapMode: TextEdit.Wrap
                color: Theme.text
                background: Rectangle { color: Theme.panel; radius: 8 }
            }
            Row {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                Rectangle {
                    width: 88
                    height: 34
                    radius: 8
                    border.color: Theme.border
                    color: "transparent"
                    Text { anchors.centerIn: parent; text: "Cancel"; color: Theme.text; font.pixelSize: 13 }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: createDlg.close()
                    }
                }
                Rectangle {
                    width: 88
                    height: 34
                    radius: 8
                    color: Theme.text
                    Text { anchors.centerIn: parent; text: "Create"; color: Theme.bg; font.pixelSize: 13; font.weight: Font.DemiBold }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            projects.createProject(nameField.text, descField.text)
                            nameField.text = ""
                            descField.text = ""
                            createDlg.close()
                        }
                    }
                }
            }
        }
        onOpened: nameField.forceActiveFocus()
    }

    Popup {
        id: importDlg
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 460
        height: 480
        padding: 20
        // "select" lists the rows to import, "preview" is the dry run at work,
        // "summary" shows what the dry run counted, "importing" is the import.
        property string view: "select"
        property var pickedList: []
        property bool loosePicked: false
        property bool anyPicked: importDlg.loosePicked ? true : importDlg.pickedList.length > 0
        readonly property bool allPicked: {
            if (!importDlg.loosePicked)
                return false
            const projects = claudeImport.projects
            for (let i = 0; i < projects.length; ++i) {
                if (importDlg.pickedList.indexOf(projects[i].uuid) < 0)
                    return false
            }
            return true
        }
        readonly property var spinFrames: ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"]

        function toggleProject(uuid) {
            const list = importDlg.pickedList.slice()
            const at = list.indexOf(uuid)
            if (at >= 0)
                list.splice(at, 1)
            else
                list.push(uuid)
            importDlg.pickedList = list
        }
        function toggleAll() {
            if (importDlg.allPicked) {
                importDlg.pickedList = []
                importDlg.loosePicked = false
                return
            }
            const ids = []
            const projects = claudeImport.projects
            for (let i = 0; i < projects.length; ++i)
                ids.push(projects[i].uuid)
            importDlg.pickedList = ids
            importDlg.loosePicked = true
        }
        function reset() {
            importDlg.view = "select"
            importDlg.pickedList = []
            importDlg.loosePicked = false
        }

        onOpened: importDlg.reset()
        onClosed: importDlg.reset()

        // Both runs end when busy goes false. A dry run lands on the summary,
        // or back on the checkboxes when it produced none. A finished import
        // lands on the confirmation screen; an error returns to the checkboxes.
        Connections {
            target: claudeImport
            function onBusyChanged() {
                if (claudeImport.busy)
                    return
                if (importDlg.view === "preview")
                    importDlg.view = claudeImport.summaryRows.length > 0 ? "summary" : "select"
                else if (importDlg.view === "importing")
                    importDlg.view = claudeImport.error.length > 0 ? "select" : "done"
            }
        }

        background: Rectangle {
            color: Theme.bg
            radius: 16
            border.color: Theme.border
        }
        ColumnLayout {
            anchors.fill: parent
            spacing: 10
            Text {
                text: "Import from Claude"
                color: Theme.text
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                visible: importDlg.view !== "done"
                text: "Reads projects from the signed-in Claude Desktop session (name, description, instructions, files, and chats). Oversize context is imported anyway; the meter turns red."
                color: Theme.muted
                wrapMode: Text.Wrap
                font.pixelSize: 12
            }
            Text {
                Layout.fillWidth: true
                visible: claudeImport.error.length > 0
                text: claudeImport.error
                color: Theme.danger
                wrapMode: Text.Wrap
                font.pixelSize: 12
            }
            // One spinner for the whole dry run and for the whole import: busy
            // is held across every request of the operation, spinner included.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: claudeImport.status.length + claudeImport.importingId.length > 0
                Text {
                    visible: claudeImport.importingId.length > 0
                    text: importDlg.spinFrames[frame]
                    color: Theme.text
                    font.pixelSize: 14
                    font.family: Theme.mono
                    property int frame: 0
                    Timer {
                        interval: 80
                        running: parent.visible
                        repeat: true
                        onTriggered: parent.frame = (parent.frame + 1) % 10
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: claudeImport.status
                    color: Theme.muted
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                }
            }

            // -- the rows to import ------------------------------------------
            Rectangle {
                visible: importDlg.view === "select"
                Layout.fillWidth: true
                height: 32
                radius: 8
                color: "transparent"
                Rectangle {
                    id: allMark
                    width: 18
                    height: 18
                    radius: 4
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.bg
                    border.color: importDlg.allPicked ? Theme.text : Theme.border
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        visible: importDlg.allPicked
                        text: "✓"
                        color: Theme.text
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                }
                Text {
                    anchors.left: allMark.right
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Select all"
                    color: Theme.text
                    font.pixelSize: 13
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: importDlg.toggleAll()
                }
            }
            ListView {
                visible: importDlg.view === "select"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: claudeImport.projects
                ScrollBar.vertical: ScrollBar {
                    // Stay visible while the rows overflow. The default bar
                    // fades, so a long list looks like it does not scroll.
                    policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    implicitWidth: 12
                    minimumSize: 0.08
                    contentItem: Rectangle {
                        implicitWidth: 8
                        radius: 4
                        color: Theme.muted
                        opacity: 0.9
                    }
                    background: Rectangle {
                        implicitWidth: 12
                        color: Theme.sidebar
                        opacity: 0.45
                    }
                }
                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: Math.max(52, importCol.height + 16)
                    radius: 10
                    color: Theme.panel
                    border.color: Theme.border
                    Rectangle {
                        id: pickMark
                        width: 18
                        height: 18
                        radius: 4
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.bg
                        border.color: importDlg.pickedList.indexOf(modelData.uuid) === -1 ? Theme.border : Theme.text
                        border.width: 1
                        Text {
                            anchors.centerIn: parent
                            visible: importDlg.pickedList.indexOf(modelData.uuid) !== -1
                            text: "✓"
                            color: Theme.text
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                    }
                    Column {
                        id: importCol
                        anchors.left: pickMark.right
                        anchors.leftMargin: 10
                        anchors.right: parent.right
                        anchors.rightMargin: 20
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2
                        Text {
                            width: parent.width
                            text: modelData.name
                            color: Theme.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            visible: modelData.description && modelData.description.length > 0
                            text: modelData.description
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: importDlg.toggleProject(modelData.uuid)
                    }
                }
            }
            Text {
                visible: importDlg.view === "select" && !claudeImport.busy
                    && claudeImport.projects.length === 0 && claudeImport.error.length === 0
                text: "No projects listed yet."
                color: Theme.muted
                font.pixelSize: 13
            }
            Rectangle {
                visible: importDlg.view === "select"
                Layout.fillWidth: true
                height: 44
                radius: 10
                color: Theme.panel
                border.color: Theme.border
                Rectangle {
                    id: looseMark
                    width: 18
                    height: 18
                    radius: 4
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.bg
                    border.color: importDlg.loosePicked ? Theme.text : Theme.border
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        visible: importDlg.loosePicked
                        text: "✓"
                        color: Theme.text
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                }
                Text {
                    anchors.left: looseMark.right
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Chats not in a project"
                    color: Theme.text
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: importDlg.loosePicked = !importDlg.loosePicked
                }
            }

            // -- what the import did ------------------------------------------
            Flickable {
                visible: importDlg.view === "done"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentWidth: width
                contentHeight: doneCol.height
                ScrollBar.vertical: ScrollBar {
                    policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    implicitWidth: 12
                    minimumSize: 0.08
                    contentItem: Rectangle {
                        implicitWidth: 8
                        radius: 4
                        color: Theme.muted
                        opacity: 0.9
                    }
                    background: Rectangle {
                        implicitWidth: 12
                        color: Theme.sidebar
                        opacity: 0.45
                    }
                }
                Column {
                    id: doneCol
                    width: parent.width - 16
                    spacing: 12
                    Text {
                        width: parent.width
                        text: "Import finished"
                        color: Theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: claudeImport.resultLines
                        Text {
                            required property string modelData
                            width: doneCol.width
                            text: modelData
                            color: Theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            // -- what the dry run counted -------------------------------------
            Flickable {
                visible: importDlg.view === "summary"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentWidth: width
                contentHeight: summaryCol.height
                ScrollBar.vertical: ScrollBar {
                    policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    implicitWidth: 12
                    minimumSize: 0.08
                    contentItem: Rectangle {
                        implicitWidth: 8
                        radius: 4
                        color: Theme.muted
                        opacity: 0.9
                    }
                    background: Rectangle {
                        implicitWidth: 12
                        color: Theme.sidebar
                        opacity: 0.45
                    }
                }
                Column {
                    id: summaryCol
                    width: parent.width - 16
                    spacing: 8
                    Repeater {
                        model: claudeImport.summaryRows
                        Rectangle {
                            required property var modelData
                            width: summaryCol.width
                            radius: 10
                            color: Theme.panel
                            border.color: Theme.border
                            implicitHeight: cardCol.implicitHeight + 20
                            height: implicitHeight
                            ColumnLayout {
                                id: cardCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 10
                                spacing: 2
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.title
                                        color: Theme.text
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        text: modelData.badge
                                        color: modelData.idle ? Theme.muted : Theme.text
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                }
                                Repeater {
                                    model: modelData.details
                                    Text {
                                        required property string modelData
                                        Layout.fillWidth: true
                                        text: "·  " + modelData
                                        color: Theme.muted
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                visible: importDlg.view === "preview" ? false
                         : importDlg.view === "importing" ? false : true
                Rectangle {
                    width: 88
                    height: 34
                    radius: 8
                    border.color: Theme.border
                    color: "transparent"
                    Text {
                        anchors.centerIn: parent
                        text: importDlg.view === "select" ? "Cancel"
                              : importDlg.view === "done" ? "Close" : "Back"
                        color: Theme.text
                        font.pixelSize: 13
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        // Cancel and Close leave the dialog. Back returns to the
                        // checkboxes and writes nothing.
                        onClicked: {
                            if (importDlg.view === "summary")
                                importDlg.view = "select"
                            else
                                importDlg.close()
                        }
                    }
                }
                Rectangle {
                    visible: importDlg.view !== "done"
                    width: 88
                    height: 34
                    radius: 8
                    color: Theme.text
                    opacity: importDlg.view === "select" ? (importDlg.anyPicked && !claudeImport.busy ? 1 : 0.45) : 1
                    Text {
                        anchors.centerIn: parent
                        text: importDlg.view === "select" ? "Okay" : "Confirm"
                        color: Theme.bg
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        // Okay only dry-runs the checked rows; the import runs
                        // after the summary is confirmed.
                        enabled: importDlg.view === "select" ? (importDlg.anyPicked && !claudeImport.busy) : true
                        onClicked: {
                            if (importDlg.view === "select") {
                                claudeImport.preview(importDlg.pickedList, importDlg.loosePicked)
                                if (claudeImport.busy)
                                    importDlg.view = "preview"
                            } else {
                                claudeImport.confirmImport()
                                if (claudeImport.busy)
                                    importDlg.view = "importing"
                            }
                        }
                    }
                }
            }
        }
    }
}
