import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Popup {
    id: root
    modal: true
    width: Math.min(860, parent.width - 32)
    height: Math.min(640, parent.height - 32)
    anchors.centerIn: Overlay.overlay
    padding: 0
    background: Rectangle {
        color: Theme.bg
        radius: 16
        border.color: Theme.border
    }

    property int category: 0
    readonly property var categories: ["General", "Models", "MCP", "Skills", "Advanced", "About"]
    property var skillList: []

    ListModel { id: draftBackends }
    ListModel { id: draftMcp }
    QtObject {
        id: draft
        property bool darkTheme: true
        property double temperature: 0.7
        property double topP: 1.0
        property int maxTokens: 0
        property bool showReasoning: true
        property bool showToolInsights: false
        property bool showArtifactInsights: false
        property bool rememberNavigatorState: false
        property bool enableArtifacts: true
        property bool includeLocalTime: true
        property bool shellEnabled: false
        property bool suggestFreeBackend: true
        property string officeBinaryPath: ""
        property string pdftotextBinaryPath: ""
        property int compactionThreshold: 80
        property bool webSearchEnabled: false
        property string webSearchProvider: "brave"
        property string webSearchApiKey: ""
        property int webFetchTimeoutSeconds: 300
        property int webFetchStallSeconds: 30
        property string imageGenUrl: ""
        property string imageGenToken: ""
    }

    function loadDraft() {
        draft.darkTheme = settings.darkTheme
        draft.temperature = settings.temperature
        draft.topP = settings.topP
        draft.maxTokens = settings.maxTokens
        draft.showReasoning = settings.showReasoning
        draft.showToolInsights = settings.showToolInsights
        draft.showArtifactInsights = settings.showArtifactInsights
        draft.rememberNavigatorState = settings.rememberNavigatorState
        draft.enableArtifacts = settings.enableArtifacts
        draft.includeLocalTime = settings.includeLocalTime
        draft.shellEnabled = settings.shellEnabled
        draft.suggestFreeBackend = settings.suggestFreeBackend
        root.skillList = settings.skillsSnapshot()
        draft.officeBinaryPath = settings.officeBinaryPath
        if (officePathField)
            officePathField.text = draft.officeBinaryPath
        draft.pdftotextBinaryPath = settings.pdftotextBinaryPath
        if (pdftotextPathField)
            pdftotextPathField.text = draft.pdftotextBinaryPath
        draft.compactionThreshold = settings.compactionThreshold
        draft.webSearchEnabled = settings.webSearchEnabled
        draft.webSearchProvider = settings.webSearchProvider
        draft.webSearchApiKey = settings.webSearchApiKey
        draft.webFetchTimeoutSeconds = settings.webFetchTimeoutSeconds
        draft.webFetchStallSeconds = settings.webFetchStallSeconds
        draft.imageGenUrl = settings.imageGenUrl
        draft.imageGenToken = settings.imageGenToken
        draftBackends.clear()
        const backends = settings.backendSnapshot()
        for (let i = 0; i < backends.length; ++i)
            draftBackends.append(backends[i])
        draftMcp.clear()
        const servers = mcp.serverSnapshot()
        for (let i = 0; i < servers.length; ++i)
            draftMcp.append(servers[i])
    }

    function saveDraft() {
        settings.darkTheme = draft.darkTheme
        settings.temperature = draft.temperature
        settings.topP = draft.topP
        settings.maxTokens = draft.maxTokens
        settings.showReasoning = draft.showReasoning
        settings.showToolInsights = draft.showToolInsights
        settings.showArtifactInsights = draft.showArtifactInsights
        settings.rememberNavigatorState = draft.rememberNavigatorState
        settings.enableArtifacts = draft.enableArtifacts
        settings.includeLocalTime = draft.includeLocalTime
        settings.shellEnabled = draft.shellEnabled
        settings.suggestFreeBackend = draft.suggestFreeBackend
        settings.officeBinaryPath = draft.officeBinaryPath
        settings.pdftotextBinaryPath = draft.pdftotextBinaryPath
        settings.compactionThreshold = draft.compactionThreshold
        settings.webSearchEnabled = draft.webSearchEnabled
        settings.webSearchProvider = draft.webSearchProvider
        settings.webSearchApiKey = draft.webSearchApiKey
        settings.webFetchTimeoutSeconds = draft.webFetchTimeoutSeconds
        settings.webFetchStallSeconds = draft.webFetchStallSeconds
        settings.imageGenUrl = draft.imageGenUrl
        settings.imageGenToken = draft.imageGenToken
        const backends = []
        for (let i = 0; i < draftBackends.count; ++i) {
            const r = draftBackends.get(i)
            backends.push({
                              backendId: r.backendId,
                              name: r.name,
                              baseUrl: r.baseUrl,
                              apiKey: r.apiKey,
                              enabled: r.enabled
                          })
        }
        settings.applyBackendSnapshot(backends)
        const servers = []
        for (let i = 0; i < draftMcp.count; ++i) {
            const s = draftMcp.get(i)
            servers.push({
                             name: s.name,
                             command: s.command,
                             args: s.args,
                             enabled: s.enabled,
                             savedName: s.savedName
                         })
        }
        mcp.applyServerSnapshot(servers)
        root.close()
    }

    onOpened: loadDraft()

    FileDialog {
        id: officeDialog
        fileMode: FileDialog.OpenFile
        title: "LibreOffice or OpenOffice binary"
        onAccepted: {
            let p = selectedFile.toString()
            if (p.indexOf("file://") === 0) {
                p = decodeURIComponent(p.substring(7))
                if (p.length >= 3 && p.charAt(0) === "/" && p.charAt(2) === ":")
                    p = p.substring(1)
            }
            draft.officeBinaryPath = p
            if (officePathField)
                officePathField.text = p
        }

    FileDialog {
        id: pdftotextDialog
        fileMode: FileDialog.OpenFile
        title: "pdftotext binary"
        onAccepted: {
            let p = selectedFile.toString()
            if (p.indexOf("file://") === 0) {
                p = decodeURIComponent(p.substring(7))
                if (p.length >= 3 && p.charAt(0) === "/" && p.charAt(2) === ":")
                    p = p.substring(1)
            }
            draft.pdftotextBinaryPath = p
            if (pdftotextPathField)
                pdftotextPathField.text = p
        }
    }
    }

    // About 80% of the Basic style handle, so sampling rows match the other controls.
    component SamplingSlider: Slider {
        id: sampling
        padding: 5
        handle: Rectangle {
            x: sampling.leftPadding + sampling.visualPosition
               * (sampling.availableWidth - width)
            y: sampling.topPadding + (sampling.availableHeight - height) / 2
            implicitWidth: 22
            implicitHeight: 22
            radius: 11
            color: sampling.pressed ? sampling.palette.light : sampling.palette.window
            border.width: sampling.visualFocus ? 2 : 1
            border.color: {
                if (sampling.activeFocus)
                    return sampling.palette.highlight
                const hi = Qt.styleHints.accessibility.contrastPreference
                if (hi !== Qt.HighContrast)
                    return sampling.enabled ? sampling.palette.mid
                                            : sampling.palette.midlight
                return sampling.enabled ? sampling.palette.windowText
                                         : sampling.palette.mid
            }
        }
    }

    // About 80% of the Basic style switch.
    component ConfigSwitch: Switch {
        id: configSwitch
        padding: 5
        indicator: Rectangle {
            implicitWidth: 45
            implicitHeight: 22
            x: configSwitch.text
               ? (configSwitch.mirrored
                  ? configSwitch.width - width - configSwitch.rightPadding
                  : configSwitch.leftPadding)
               : configSwitch.leftPadding
                 + (configSwitch.availableWidth - width) / 2
            y: configSwitch.topPadding
               + (configSwitch.availableHeight - height) / 2
            radius: 6
            color: configSwitch.checked ? configSwitch.palette.dark
                                         : configSwitch.palette.midlight
            Rectangle {
                x: Math.max(0, Math.min(parent.width - width,
                           configSwitch.visualPosition * parent.width - width / 2))
                y: (parent.height - height) / 2
                width: 22
                height: 22
                radius: 11
                color: configSwitch.down ? configSwitch.palette.light
                                          : configSwitch.palette.window
                border.width: configSwitch.visualFocus ? 2 : 1
                border.color: {
                    if (configSwitch.visualFocus)
                        return configSwitch.palette.highlight
                    const hi = Qt.styleHints.accessibility.contrastPreference
                    if (hi !== Qt.HighContrast)
                        return configSwitch.enabled ? configSwitch.palette.mid
                                                     : configSwitch.palette.midlight
                    return configSwitch.palette.windowText
                }
                Behavior on x {
                    enabled: !configSwitch.down
                    SmoothedAnimation { velocity: 200 }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 52
            Text {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 20
                text: "Settings"
                color: Theme.text
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.hairline
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            Rectangle {
                Layout.preferredWidth: 200
                Layout.fillHeight: true
                color: Theme.sidebar
                Column {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 4
                    Repeater {
                        model: root.categories
                        Rectangle {
                            required property int index
                            required property string modelData
                            width: parent.width
                            height: 36
                            radius: 8
                            color: root.category === index ? Theme.selected : (catHover.containsMouse ? Theme.hover : "transparent")
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.left: parent.left
                                anchors.leftMargin: 12
                                text: modelData
                                color: Theme.text
                                font.pixelSize: 14
                            }
                            MouseArea {
                                id: catHover
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.category = index
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.preferredWidth: 1
                Layout.fillHeight: true
                color: Theme.hairline
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: root.category

                // 0 — General (theme + sampling)
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 16

                        Item { Layout.preferredHeight: 4 }

                        Text {
                            text: "Appearance"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "Theme"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        Row {
                            Layout.leftMargin: 24
                            spacing: 8
                            Repeater {
                                model: [
                                    { label: "Dark", dark: true },
                                    { label: "Light", dark: false }
                                ]
                                Rectangle {
                                    required property var modelData
                                    width: modeLab.implicitWidth + 20
                                    height: 26
                                    radius: 13
                                    color: draft.darkTheme === modelData.dark ? Theme.text : Theme.hover
                                    Text {
                                        id: modeLab
                                        anchors.centerIn: parent
                                        text: modelData.label
                                        color: draft.darkTheme === modelData.dark ? Theme.bg : Theme.text
                                        font.pixelSize: 11
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: draft.darkTheme = modelData.dark
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            Layout.topMargin: 8
                            radius: 12
                            color: Theme.panel
                            implicitHeight: navRow.height + 24
                            SettingsToggleRow {
                                id: navRow
                                x: 16
                                y: 12
                                width: parent.width - 32
                                title: "Remember navigator state"
                                help: "Keep Projects, Favorites, and Chats expanded or collapsed across restarts. Off always opens them collapsed."
                                checked: draft.rememberNavigatorState
                                onToggled: draft.rememberNavigatorState = !draft.rememberNavigatorState
                            }
                        }

                        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24; height: 1; color: Theme.hairline }

                        Text {
                            text: "Insights"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "Reasoning, tool, and artifact details in the transcript. Off still leaves a click to reveal them on a message."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: insightCol.height + 24
                            Column {
                                id: insightCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 12
                                SettingsToggleRow {
                                    width: parent.width
                                    title: "Show reasoning insights"
                                    help: "Open thought blocks by default, with a short preview and Show more."
                                    checked: draft.showReasoning
                                    onToggled: draft.showReasoning = !draft.showReasoning
                                }
                                Rectangle { width: parent.width; height: 1; color: Theme.hairline }
                                SettingsToggleRow {
                                    width: parent.width
                                    title: "Show tool insights"
                                    help: "Open tool results by default. Off keeps them behind a click."
                                    checked: draft.showToolInsights
                                    onToggled: draft.showToolInsights = !draft.showToolInsights
                                }
                                Rectangle { width: parent.width; height: 1; color: Theme.hairline }
                                SettingsToggleRow {
                                    width: parent.width
                                    title: "Show artifact insights"
                                    help: "Show a short source preview in the chat. Off keeps HTML, markdown, and large dumps behind a click so scrolling stays smooth."
                                    checked: draft.showArtifactInsights
                                    onToggled: draft.showArtifactInsights = !draft.showArtifactInsights
                                }
                            }
                        }

                        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24; height: 1; color: Theme.hairline }

                        Text {
                            text: "Sampling"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            Text { text: "Temperature " + draft.temperature.toFixed(2); color: Theme.text; Layout.preferredWidth: 160 }
                            SamplingSlider {
                                Layout.fillWidth: true
                                from: 0; to: 2; value: draft.temperature
                                onMoved: draft.temperature = value
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            Text { text: "Top-p " + draft.topP.toFixed(2); color: Theme.text; Layout.preferredWidth: 160 }
                            SamplingSlider {
                                Layout.fillWidth: true
                                from: 0; to: 1; value: draft.topP
                                onMoved: draft.topP = value
                            }
                        }
                        RowLayout {
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            Text { text: "Max tokens"; color: Theme.text }
                            SpinBox {
                                from: 0; to: 128000; stepSize: 256
                                value: draft.maxTokens
                                onValueModified: draft.maxTokens = value
                            }
                            Text { text: "0 = server default"; color: Theme.muted; font.pixelSize: 12 }
                        }

                        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24; height: 1; color: Theme.hairline }

                        Text {
                            text: "Web search"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "The model can call a search tool when Tools is on for that model. A Web toggle appears in the composer."
                            color: Theme.muted
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Rectangle {
                            Layout.leftMargin: 24
                            width: webEnLab.implicitWidth + 20
                            height: 26
                            radius: 13
                            color: draft.webSearchEnabled ? Theme.text : Theme.hover
                            Text {
                                id: webEnLab
                                anchors.centerIn: parent
                                text: draft.webSearchEnabled ? "Enabled" : "Disabled"
                                color: draft.webSearchEnabled ? Theme.bg : Theme.text
                                font.pixelSize: 11
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: draft.webSearchEnabled = !draft.webSearchEnabled
                            }
                        }
                        Text {
                            text: "Provider"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        Row {
                            Layout.leftMargin: 24
                            spacing: 8
                            Repeater {
                                model: [
                                    { id: "brave", label: "Brave" },
                                    { id: "tavily", label: "Tavily" },
                                    { id: "exa", label: "Exa" }
                                ]
                                Rectangle {
                                    required property var modelData
                                    width: webProvLab.implicitWidth + 20
                                    height: 26
                                    radius: 13
                                    color: draft.webSearchProvider === modelData.id ? Theme.text : Theme.hover
                                    Text {
                                        id: webProvLab
                                        anchors.centerIn: parent
                                        text: modelData.label
                                        color: draft.webSearchProvider === modelData.id ? Theme.bg : Theme.text
                                        font.pixelSize: 11
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: draft.webSearchProvider = modelData.id
                                    }
                                }
                            }
                        }
                        Text {
                            text: "API key"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        TextField {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            echoMode: TextInput.Password
                            text: draft.webSearchApiKey
                            placeholderText: draft.webSearchProvider === "brave"
                                             ? "Brave Search API key"
                                             : (draft.webSearchProvider === "tavily" ? "Tavily API key" : "Exa API key")
                            color: Theme.text
                            onTextChanged: draft.webSearchApiKey = text
                            background: Rectangle { color: Theme.panel; radius: 8; border.color: Theme.border }
                        }
                        Text {
                            text: "Page fetch time limit"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        RowLayout {
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            spacing: 12
                            SpinBox {
                                from: settings.webFetchTimeoutMin
                                to: settings.webFetchTimeoutMax
                                stepSize: 30
                                editable: true
                                value: draft.webFetchTimeoutSeconds
                                onValueModified: draft.webFetchTimeoutSeconds = value
                            }
                            Text { text: "seconds"; color: Theme.text; font.pixelSize: 13 }
                        }
                        Text {
                            text: "The most time one page fetch may take in total, including redirects. Default "
                                  + settings.webFetchTimeoutDefault + " s. A fetch is also stopped sooner if it stalls; see Advanced."
                            color: Theme.muted
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Item { Layout.preferredHeight: 20 }

                        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24; height: 1; color: Theme.hairline }

                        Text {
                            text: "Image generation"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "A separate image server renders images on command from the model. Empty URL disables the feature."
                            color: Theme.muted
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Text {
                            text: "Server URL"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        TextField {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            text: draft.imageGenUrl
                            placeholderText: "http://host:port"
                            color: Theme.text
                            onTextChanged: draft.imageGenUrl = text
                            background: Rectangle { color: Theme.panel; radius: 8; border.color: Theme.border }
                        }
                        Text {
                            text: "Token"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        TextField {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            echoMode: TextInput.Password
                            text: draft.imageGenToken
                            placeholderText: "Bearer token"
                            color: Theme.text
                            onTextChanged: draft.imageGenToken = text
                            background: Rectangle { color: Theme.panel; radius: 8; border.color: Theme.border }
                        }
                        Button {
                            Layout.leftMargin: 24
                            text: "Test connection"
                             enabled: draft.imageGenUrl.trim().length > 0
                             onClicked: {
                                 settings.testImageConnection(draft.imageGenUrl)
                             }
                        }
                        Text {
                            id: imageGenTestLine
                            text: ""
                            color: Theme.muted
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Connections {
                            target: settings
                            function onImageGenTestResult(ok, message) {
                                if (ok) {
                                    imageGenTestLine.text = "Connected: " + message
                                    imageGenTestLine.color = Theme.text
                                } else {
                                    imageGenTestLine.text = "Connection failed: " + message
                                    imageGenTestLine.color = Theme.danger
                                }
                            }
                        }

                        Item { Layout.preferredHeight: 20 }
                    }
                }

                // 1 — Models
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 14

                        Item { Layout.preferredHeight: 4 }

                        Text {
                            text: "Backends"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "OpenAI-compatible endpoints. Every enabled backend contributes its models to the picker as backend / model."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Repeater {
                            model: draftBackends
                            Rectangle {
                                required property int index
                                required property string backendId
                                required property string name
                                required property string baseUrl
                                required property string apiKey
                                Layout.fillWidth: true
                                Layout.leftMargin: 24
                                Layout.rightMargin: 24
                                radius: 12
                                color: Theme.panel
                                border.color: Theme.border
                                opacity: enToggle.checked ? 1.0 : 0.5
                                implicitHeight: beCol.height + 20
                                ColumnLayout {
                                    id: beCol
                                    x: 12
                                    y: 10
                                    width: parent.width - 24
                                    spacing: 6
                                    RowLayout {
                                        Layout.fillWidth: true
                                        TextField {
                                            Layout.fillWidth: true
                                            text: name
                                            onTextEdited: draftBackends.setProperty(index, "name", text)
                                        }
                                        ConfigSwitch {
                                            id: enToggle
                                            checked: !!draftBackends.get(index).enabled
                                            onToggled: draftBackends.setProperty(index, "enabled", checked)
                                            text: "Enabled"
                                        }
                                        Text {
                                            text: "Remove"
                                            color: Theme.danger
                                            visible: draftBackends.count > 1
                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: draftBackends.remove(index)
                                            }
                                        }
                                    }
                                    TextField {
                                        Layout.fillWidth: true
                                        text: baseUrl
                                        placeholderText: "http://127.0.0.1:11434/v1"
                                        onTextEdited: draftBackends.setProperty(index, "baseUrl", text)
                                    }
                                    TextField {
                                        Layout.fillWidth: true
                                        text: apiKey
                                        placeholderText: "API key (optional, default ollama)"
                                        echoMode: TextInput.Password
                                        onTextEdited: draftBackends.setProperty(index, "apiKey", text)
                                    }
                                }
                            }
                        }
                        Button {
                            Layout.leftMargin: 24
                            text: "Add backend"
                            onClicked: {
                                draftBackends.append({
                                                         backendId: settings.makeId(),
                                                         name: "Custom",
                                                         baseUrl: "http://127.0.0.1:11434/v1",
                                                         apiKey: "",
                                                         enabled: true
                                                     })
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: slotRow.height + 24
                            SettingsToggleRow {
                                id: slotRow
                                x: 16
                                y: 12
                                width: parent.width - 32
                                title: "Suggest a free server when this one is busy"
                                help: "Before a send, a llama.cpp server is asked for a free slot. When it has none, other enabled servers that list the same model "
                                      + "and have one are offered. Off sends as usual. Ollama is never checked."
                                checked: draft.suggestFreeBackend
                                onToggled: draft.suggestFreeBackend = !draft.suggestFreeBackend
                            }
                        }

                        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24; height: 1; color: Theme.hairline }

                        Text {
                            text: "Model capabilities"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                            Layout.topMargin: 8
                        }
                        Text {
                            text: "Auto-detected where the backend advertises them (Ollama). llama.cpp can't, so set those yourself. Changes apply immediately."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Text {
                            text: "Effort is per model. The levels it accepts are the ones offered for its default and in the chat."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Text {
                            visible: text !== ""
                            text: settings.contextWarning
                            color: Theme.warning
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Text {
                            visible: !settings.modelTools && mcp.toolCount > 0
                            text: "MCP servers are running with " + mcp.toolCount + " tools, but Tools is off for "
                                  + settings.currentModel + ", so it is not told about them. Turn Tools on below if the model can call tools."
                            color: Theme.warning
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }
                        Text {
                            visible: settings.models.rowCount() === 0
                            text: "No models yet — enable a reachable backend below and Save."
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        Repeater {
                            model: settings.models
                            Rectangle {
                                required property int index
                                required property string backendId
                                required property string name
                                required property string label
                                required property bool capVision
                                required property bool capTools
                                required property bool capThinking
                                required property bool capAudio
                                required property bool capAdvertised
                                required property bool capOverridden
                                required property string contextLabel
                                required property string effortLevels
                                required property string effortDefault
                                required property string effortPermitted
                                required property bool hidden
                                Layout.fillWidth: true
                                Layout.leftMargin: 24
                                Layout.rightMargin: 24
                                radius: 12
                                color: Theme.panel
                                implicitHeight: capCol.height + 20
                                ColumnLayout {
                                    id: capCol
                                    x: 12
                                    y: 10
                                    width: parent.width - 24
                                    spacing: 8
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text {
                                            Layout.fillWidth: true
                                            text: label + (hidden ? "  (hidden)" : "")
                                            color: hidden ? Theme.muted : Theme.text
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                        }
                                        Text {
                                            text: "ctx"
                                            color: Theme.muted
                                            font.pixelSize: 11
                                        }
                                        ContextCombo {
                                            value: contextLabel
                                            onCommitted: function(text) {
                                                settings.setModelContextFromText(backendId, name, text)
                                            }
                                        }
                                        Text {
                                            text: capOverridden ? "custom" : (capAdvertised ? "auto" : "guessed")
                                            color: Theme.muted
                                            font.pixelSize: 11
                                        }
                                        Text {
                                            visible: capOverridden
                                            text: "Reset"
                                            color: Theme.text
                                            font.pixelSize: 11
                                            leftPadding: 6
                                            MouseArea {
                                                anchors.fill: parent
                                                anchors.margins: -6
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: settings.resetModelCapsFor(backendId, name)
                                            }
                                        }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        Flow {
                                            Layout.fillWidth: true
                                            spacing: 12
                                            Repeater {
                                                model: [
                                                    { feat: "vision", label: "Vision", on: capVision },
                                                    { feat: "tools", label: "Tools", on: capTools },
                                                    { feat: "thinking", label: "Thinking", on: capThinking },
                                                    { feat: "audio", label: "Audio", on: capAudio }
                                                ]
                                                Row {
                                                    required property var modelData
                                                    spacing: 6
                                                    height: 21
                                                    Text {
                                                        anchors.verticalCenter: parent.verticalCenter
                                                        text: modelData.label
                                                        color: Theme.text
                                                        font.pixelSize: 11
                                                    }
                                                    Rectangle {
                                                        width: 35
                                                        height: 21
                                                        radius: 10
                                                        color: modelData.on ? Theme.text : Theme.hover
                                                        Rectangle {
                                                            width: 17
                                                            height: 17
                                                            radius: 8
                                                            y: 2
                                                            x: modelData.on ? parent.width - width - 2 : 2
                                                            color: modelData.on ? Theme.bg : Theme.muted
                                                        }
                                                        MouseArea {
                                                            anchors.fill: parent
                                                            cursorShape: Qt.PointingHandCursor
                                                            onClicked: settings.setModelCap(backendId, name,
                                                                                            modelData.feat,
                                                                                            !modelData.on)
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                        // Kept out of the model picker, so it cannot be chosen by mistake.
                                        Rectangle {
                                            Layout.alignment: Qt.AlignRight | Qt.AlignTop
                                            Layout.preferredWidth: hideLab.implicitWidth + 21
                                            Layout.preferredHeight: 24
                                            radius: 12
                                            color: hidden ? Theme.text : Theme.hover
                                            Text {
                                                id: hideLab
                                                anchors.centerIn: parent
                                                text: "Hide from selection"
                                                color: hidden ? Theme.bg : Theme.text
                                                font.pixelSize: 11
                                            }
                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: settings.setModelHidden(backendId, name, !hidden)
                                            }
                                        }
                                    }
                                    Column {
                                        id: effortCol
                                        visible: capThinking
                                        Layout.fillWidth: true
                                        spacing: 8
                                        readonly property var accepted: effortLevels.length === 0 ? []
                                                                                                  : effortLevels.split(",")
                                        function levelPermitted(value) {
                                            if (effortPermitted.length === 0)
                                                return true
                                            return effortPermitted.split(",").indexOf(value) >= 0
                                        }
                                        readonly property var defaultChoices: {
                                            const out = [{ value: "", label: "Off" }]
                                            const catalog = settings.effortCatalog
                                            for (let i = 0; i < catalog.length; ++i) {
                                                if (accepted.indexOf(catalog[i].value) >= 0)
                                                    out.push(catalog[i])
                                            }
                                            return out
                                        }
                                        Flow {
                                            width: parent.width
                                            spacing: 6
                                            Text {
                                                text: "Effort"
                                                color: Theme.muted
                                                font.pixelSize: 11
                                                width: 52
                                                height: 22
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                            Repeater {
                                                model: settings.effortCatalog
                                                Rectangle {
                                                    required property var modelData
                                                    readonly property bool permitted: {
                                                        return effortCol.levelPermitted(
                                                            modelData.value)
                                                    }
                                                    readonly property bool on: {
                                                        const levels = effortCol.accepted
                                                        return permitted && levels.indexOf(modelData.value) >= 0
                                                    }
                                                    width: effortLab.implicitWidth + 18
                                                    height: 22
                                                    radius: 11
                                                    color: on ? Theme.text : Theme.hover
                                                    Text {
                                                        id: effortLab
                                                        anchors.centerIn: parent
                                                        text: modelData.label
                                                        color: {
                                                            if (!permitted)
                                                                return Theme.muted
                                                            return on ? Theme.bg : Theme.text
                                                        }
                                                        font.pixelSize: 11
                                                    }
                                                    MouseArea {
                                                        anchors.fill: parent
                                                        enabled: permitted
                                                        cursorShape: {
                                                            if (permitted)
                                                                return Qt.PointingHandCursor
                                                            return Qt.ArrowCursor
                                                        }
                                                        onClicked: settings.setEffortAccepted(backendId, name,
                                                                                              modelData.value, !on)
                                                    }
                                                }
                                            }
                                        }
                                        Flow {
                                            width: parent.width
                                            spacing: 6
                                            Text {
                                                text: "Default"
                                                color: Theme.muted
                                                font.pixelSize: 11
                                                width: 52
                                                height: 22
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                            Repeater {
                                                model: effortCol.defaultChoices
                                                Rectangle {
                                                    required property var modelData
                                                    readonly property bool on: effortDefault === modelData.value
                                                    width: defaultLab.implicitWidth + 18
                                                    height: 22
                                                    radius: 11
                                                    color: on ? Theme.text : Theme.hover
                                                    Text {
                                                        id: defaultLab
                                                        anchors.centerIn: parent
                                                        text: modelData.label
                                                        color: on ? Theme.bg : Theme.text
                                                        font.pixelSize: 11
                                                    }
                                                    MouseArea {
                                                        anchors.fill: parent
                                                        cursorShape: Qt.PointingHandCursor
                                                        onClicked: settings.setDefaultThinkingFor(backendId, name,
                                                                                                  modelData.value)
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        Item { Layout.preferredHeight: 20 }
                    }
                }

                // 2 — MCP
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 12

                        Item { Layout.preferredHeight: 4 }

                        Text {
                            text: "MCP servers"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "Claude Desktop–compatible mcpServers JSON.\n" + mcp.configPath
                            color: Theme.muted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Repeater {
                            model: draftMcp
                            Rectangle {
                                required property int index
                                required property string name
                                required property string command
                                required property string args
                                required property bool enabled
                                required property string state
                                required property int toolCount
                                required property string error
                                required property string savedName
                                // Name, command, and args are a draft until Save.
                                // Restart still talks to the server under savedName.
                                property bool editing: false
                                Layout.fillWidth: true
                                Layout.leftMargin: 24
                                Layout.rightMargin: 24
                                radius: 12
                                color: Theme.panel
                                implicitHeight: mcpCol.height + 16
                                ColumnLayout {
                                    id: mcpCol
                                    x: 12
                                    y: 8
                                    width: parent.width - 24
                                    spacing: 6
                                    RowLayout {
                                        Layout.fillWidth: true
                                        ConfigSwitch {
                                            checked: enabled
                                            onToggled: draftMcp.setProperty(index, "enabled", checked)
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Text {
                                                visible: !editing
                                                text: name + (state.length ? ("  ·  " + state) : "")
                                                color: Theme.text
                                            }
                                            Text {
                                                visible: !editing
                                                text: command + (args.length ? (" " + args) : "")
                                                color: Theme.muted
                                                font.pixelSize: 11
                                                wrapMode: Text.Wrap
                                                Layout.fillWidth: true
                                            }
                                            Text {
                                                visible: error.length > 0
                                                text: error
                                                color: Theme.danger
                                                font.pixelSize: 11
                                                wrapMode: Text.Wrap
                                                Layout.fillWidth: true
                                            }
                                        }
                                        Text { text: toolCount + " tools"; color: Theme.muted }
                                        Button {
                                            text: editing ? "Done" : "Edit"
                                            onClicked: {
                                                if (!editing) {
                                                    nameField.text = name
                                                    cmdField.text = command
                                                    argsField.text = args
                                                }
                                                editing = !editing
                                            }
                                        }
                                        Button {
                                            text: "Restart"
                                            // A row added in this draft is not running yet.
                                            enabled: state.length > 0
                                            onClicked: mcp.restart(savedName.length ? savedName : name)
                                        }
                                        Button { text: "Remove"; onClicked: draftMcp.remove(index) }
                                    }
                                    TextField {
                                        id: nameField
                                        visible: editing
                                        Layout.fillWidth: true
                                        placeholderText: "name"
                                        onTextEdited: draftMcp.setProperty(index, "name", text)
                                    }
                                    TextField {
                                        id: cmdField
                                        visible: editing
                                        Layout.fillWidth: true
                                        placeholderText: "command"
                                        onTextEdited: draftMcp.setProperty(index, "command", text)
                                    }
                                    TextField {
                                        id: argsField
                                        visible: editing
                                        Layout.fillWidth: true
                                        placeholderText: "args"
                                        onTextEdited: draftMcp.setProperty(index, "args", text)
                                    }
                                    Text {
                                        visible: editing
                                        text: "Applies when you save. Restart uses the saved server."
                                        color: Theme.muted
                                        font.pixelSize: 11
                                        wrapMode: Text.Wrap
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }

                        Text {
                            text: "Add server"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                            Layout.topMargin: 8
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            TextField { id: mcpName; placeholderText: "name"; Layout.preferredWidth: 110 }
                            TextField { id: mcpCmd; placeholderText: "command"; Layout.preferredWidth: 130 }
                            TextField { id: mcpArgs; placeholderText: "args"; Layout.fillWidth: true }
                            Button {
                                text: "Add"
                                onClicked: {
                                    const addedName = mcpName.text.length ? mcpName.text : "server"
                                    for (let i = 0; i < draftMcp.count; ++i) {
                                        if (draftMcp.get(i).name === addedName)
                                            return
                                    }
                                    draftMcp.append({
                                                        name: addedName,
                                                        command: mcpCmd.text,
                                                        args: mcpArgs.text,
                                                        enabled: true,
                                                        state: "",
                                                        toolCount: 0,
                                                        error: "",
                                                        savedName: addedName
                                                    })
                                    mcpName.text = ""
                                    mcpCmd.text = ""
                                    mcpArgs.text = ""
                                }
                            }
                        }

                        Text {
                            text: "Server log"
                            color: Theme.muted
                            font.pixelSize: 12
                            Layout.leftMargin: 24
                        }
                        TextArea {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 120
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            readOnly: true
                            text: mcp.logText
                            wrapMode: TextEdit.Wrap
                            color: Theme.muted
                            font.family: Theme.mono
                            font.pixelSize: 11
                            background: Rectangle { color: Theme.panel; radius: 8 }
                        }
                        Item { Layout.preferredHeight: 20 }
                    }
                }

                // 3 — Skills
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 8

                        Item { Layout.preferredHeight: 8 }

                        Text {
                            text: "Skills"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "A skill is a folder holding a SKILL.md: a name and a description at the top, then instructions. "
                                  + "The model sees the names and descriptions, and loads a skill's instructions when a request calls for it. "
                                  + "Needs a model with Tools on."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: shellRow.height + 24
                            SettingsToggleRow {
                                id: shellRow
                                x: 16
                                y: 12
                                width: parent.width - 32
                                title: "Run commands"
                                help: "Let the model run shell commands (" + settings.skillsShellName + ") on this computer, as most skills need. "
                                      + "Each command is shown to you first; you can allow it once or for the rest of the chat."
                                checked: draft.shellEnabled
                                onToggled: draft.shellEnabled = !draft.shellEnabled
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: skillsCol.height + 24
                            ColumnLayout {
                                id: skillsCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 8
                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: root.skillList.length === 0 ? "No skills installed"
                                              : root.skillList.length + (root.skillList.length === 1 ? " skill" : " skills")
                                        color: Theme.text
                                        font.pixelSize: 14
                                        Layout.fillWidth: true
                                    }
                                    Button { text: "Refresh"; onClicked: root.skillList = settings.skillsSnapshot() }
                                    Button { text: "Open folder"; onClicked: settings.openSkillsFolder() }
                                }
                                Text {
                                    text: settings.skillsFolder
                                    color: Theme.muted
                                    font.pixelSize: 11
                                    font.family: Theme.mono
                                    wrapMode: Text.WrapAnywhere
                                    Layout.fillWidth: true
                                }
                                Repeater {
                                    model: root.skillList
                                    ColumnLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Layout.topMargin: 4
                                        spacing: 2
                                        Text {
                                            text: modelData.name
                                            color: Theme.text
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                        }
                                        Text {
                                            text: modelData.description === "" ? "No description: add one to SKILL.md so the model knows when to use it."
                                                                               : modelData.description
                                            color: modelData.description === "" ? Theme.warning : Theme.muted
                                            font.pixelSize: 12
                                            wrapMode: Text.Wrap
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // 4 — Advanced
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 8

                        Item { Layout.preferredHeight: 8 }

                        Text {
                            text: "Advanced"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "How Shammy manages a long conversation, extra document features, and how long it waits on web pages."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: artRow.height + 24
                            SettingsToggleRow {
                                id: artRow
                                x: 16
                                y: 12
                                width: parent.width - 32
                                title: "Enable artifacts"
                                help: "Extract standalone documents and code into a side pane."
                                checked: draft.enableArtifacts
                                onToggled: draft.enableArtifacts = !draft.enableArtifacts
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: timeRow.height + 24
                            SettingsToggleRow {
                                id: timeRow
                                x: 16
                                y: 12
                                width: parent.width - 32
                                title: "Include local date and time"
                                help: "Tell the model the current weekday, date, time, and timezone from this computer. Recalculated on every reply."
                                checked: draft.includeLocalTime
                                onToggled: draft.includeLocalTime = !draft.includeLocalTime
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: compactCol.height + 24
                            ColumnLayout {
                                id: compactCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 8
                                Text { text: "Compaction threshold"; color: Theme.text; font.pixelSize: 14 }
                                Text {
                                    text: "When context use reaches this percent, older turns are summarized so the chat can continue. Type /compact to run it now."
                                    color: Theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 12
                                    Text {
                                        text: Math.round(draft.compactionThreshold) + "%"
                                        color: {
                                            const p = draft.compactionThreshold
                                            if (p < 80)
                                                return Theme.text
                                            const t = Math.min(1, Math.max(0, (p - 80) / 10))
                                            return Qt.rgba(
                                                (245 + (239 - 245) * t) / 255,
                                                (158 + (68 - 158) * t) / 255,
                                                (11 + (68 - 11) * t) / 255,
                                                1)
                                        }
                                        font.pixelSize: 18
                                        font.weight: Font.DemiBold
                                        font.family: Theme.mono
                                        Layout.preferredWidth: 56
                                    }
                                    Slider {
                                        id: compactSlider
                                        Layout.fillWidth: true
                                        padding: 5
                                        from: 20
                                        to: 90
                                        stepSize: 1
                                        value: draft.compactionThreshold
                                        onMoved: draft.compactionThreshold = Math.min(90, Math.round(value))
                                        handle: Rectangle {
                                            x: compactSlider.leftPadding
                                               + compactSlider.visualPosition
                                               * (compactSlider.availableWidth - width)
                                            y: compactSlider.topPadding
                                               + (compactSlider.availableHeight - height) / 2
                                            implicitWidth: 14
                                            implicitHeight: 14
                                            radius: 7
                                            color: {
                                                const p = draft.compactionThreshold
                                                if (p < 80)
                                                    return Theme.text
                                                const t = Math.min(1, Math.max(0, (p - 80) / 10))
                                                return Qt.rgba(
                                                    (245 + (239 - 245) * t) / 255,
                                                    (158 + (68 - 158) * t) / 255,
                                                    (11 + (68 - 11) * t) / 255,
                                                    1)
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: stallCol.height + 24
                            ColumnLayout {
                                id: stallCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 8
                                Text { text: "Web fetch stall timeout"; color: Theme.text; font.pixelSize: 14 }
                                Text {
                                    text: "A page fetch is abandoned when no data at all arrives for this long. The timer restarts whenever more data arrives, so a slow but steady download is not cut off. Default "
                                          + settings.webFetchStallDefault + " s."
                                    color: Theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                                RowLayout {
                                    spacing: 12
                                    SpinBox {
                                        from: settings.webFetchStallMin
                                        to: settings.webFetchStallMax
                                        stepSize: 5
                                        editable: true
                                        value: draft.webFetchStallSeconds
                                        onValueModified: draft.webFetchStallSeconds = value
                                    }
                                    Text { text: "seconds"; color: Theme.text; font.pixelSize: 13 }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: officeCol.height + 24
                            ColumnLayout {
                                id: officeCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 8
                                readonly property string resolved: settings.resolveOfficeBinary(draft.officeBinaryPath)
                                readonly property bool hasOverride: draft.officeBinaryPath.trim().length > 0
                                readonly property bool autodetected: !hasOverride && resolved.length > 0
                                readonly property bool customOk: hasOverride && resolved.length > 0
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        text: "LibreOffice / OpenOffice"
                                        color: Theme.text
                                        font.pixelSize: 14
                                    }
                                    Rectangle {
                                        visible: officeCol.autodetected
                                        width: officeAutoLab.implicitWidth + 13
                                        height: 16
                                        radius: 8
                                        color: Theme.text
                                        Text {
                                            id: officeAutoLab
                                            anchors.centerIn: parent
                                            text: "Autodetected"
                                            color: Theme.bg
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Rectangle {
                                        visible: officeCol.customOk
                                        width: officeCustomLab.implicitWidth + 13
                                        height: 16
                                        radius: 8
                                        color: "transparent"
                                        border.color: Theme.border
                                        Text {
                                            id: officeCustomLab
                                            anchors.centerIn: parent
                                            text: "Custom"
                                            color: Theme.muted
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Item { Layout.fillWidth: true }
                                }
                                Text {
                                    text: "Used to export HTML and markdown artifacts to Word (.docx). Leave blank to use a detected install."
                                    color: Theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    TextField {
                                        id: officePathField
                                        Layout.fillWidth: true
                                        text: draft.officeBinaryPath
                                        placeholderText: settings.officeDetectedPath.length
                                                         ? settings.officeDetectedPath
                                                         : "Path to soffice"
                                        color: Theme.text
                                        onTextChanged: draft.officeBinaryPath = text
                                        background: Rectangle { color: Theme.bg; radius: 8; border.color: Theme.border }
                                    }
                                    Rectangle {
                                        width: officeBrowseLab.implicitWidth + 24
                                        height: 32
                                        radius: 8
                                        color: officeBrowseHover.containsMouse ? Theme.hover : "transparent"
                                        border.color: Theme.border
                                        Text {
                                            id: officeBrowseLab
                                            anchors.centerIn: parent
                                            text: "Browse"
                                            color: Theme.text
                                            font.pixelSize: 13
                                        }
                                        MouseArea {
                                            id: officeBrowseHover
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: officeDialog.open()
                                        }
                                    }
                                }
                                Text {
                                    text: {
                                        if (officeCol.autodetected)
                                            return "Autodetected — Word export will use " + officeCol.resolved
                                        if (officeCol.customOk)
                                            return "Word export will use " + officeCol.resolved
                                        if (draft.officeBinaryPath.trim().length)
                                            return "That path is not a usable LibreOffice or OpenOffice binary."
                                        return "Not found. Install LibreOffice or OpenOffice, or set the path to soffice."
                                    }
                                    color: officeCol.resolved.length ? Theme.muted : Theme.danger
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: pdfCol.height + 24
                            ColumnLayout {
                                id: pdfCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 8
                                readonly property string resolved: settings.resolvePdftotext(draft.pdftotextBinaryPath)
                                readonly property bool hasOverride: draft.pdftotextBinaryPath.trim().length > 0
                                readonly property bool autodetected: !hasOverride && resolved.length > 0
                                readonly property bool customOk: hasOverride && resolved.length > 0
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        text: "PDF text (pdftotext)"
                                        color: Theme.text
                                        font.pixelSize: 14
                                    }
                                    Rectangle {
                                        visible: pdfCol.autodetected
                                        width: pdfAutoLab.implicitWidth + 13
                                        height: 16
                                        radius: 8
                                        color: Theme.text
                                        Text {
                                            id: pdfAutoLab
                                            anchors.centerIn: parent
                                            text: "Autodetected"
                                            color: Theme.bg
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Rectangle {
                                        visible: pdfCol.customOk
                                        width: pdfCustomLab.implicitWidth + 13
                                        height: 16
                                        radius: 8
                                        color: "transparent"
                                        border.color: Theme.border
                                        Text {
                                            id: pdfCustomLab
                                            anchors.centerIn: parent
                                            text: "Custom"
                                            color: Theme.muted
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Item { Layout.fillWidth: true }
                                }
                                Text {
                                    text: "Used to read PDFs attached to chats and added to projects. PDFs are supported only while it is found. Leave blank to use a detected install."
                                    color: Theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    TextField {
                                        id: pdftotextPathField
                                        Layout.fillWidth: true
                                        text: draft.pdftotextBinaryPath
                                        placeholderText: settings.pdftotextDetectedPath.length
                                                         ? settings.pdftotextDetectedPath
                                                         : "Path to pdftotext"
                                        color: Theme.text
                                        onTextChanged: draft.pdftotextBinaryPath = text
                                        background: Rectangle { color: Theme.bg; radius: 8; border.color: Theme.border }
                                    }
                                    Rectangle {
                                        width: pdfBrowseLab.implicitWidth + 24
                                        height: 32
                                        radius: 8
                                        color: pdfBrowseHover.containsMouse ? Theme.hover : "transparent"
                                        border.color: Theme.border
                                        Text {
                                            id: pdfBrowseLab
                                            anchors.centerIn: parent
                                            text: "Browse"
                                            color: Theme.text
                                            font.pixelSize: 13
                                        }
                                        MouseArea {
                                            id: pdfBrowseHover
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: pdftotextDialog.open()
                                        }
                                    }
                                }
                                Text {
                                    text: {
                                        if (pdfCol.autodetected)
                                            return "Autodetected — PDFs will be read with " + pdfCol.resolved
                                        if (pdfCol.customOk)
                                            return "PDFs will be read with " + pdfCol.resolved
                                        if (draft.pdftotextBinaryPath.trim().length)
                                            return "That path is not a usable pdftotext binary. PDFs can't be read until it is fixed."
                                        return "Not found, so PDFs can't be attached or added to projects. Install poppler-utils (Debian/Ubuntu: sudo apt install poppler-utils), or set the path to pdftotext."
                                    }
                                    color: pdfCol.resolved.length ? Theme.muted : Theme.danger
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                            }
                        }

                        Item { Layout.preferredHeight: 20 }
                    }
                }

                // 5 — About
                ScrollView {
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: Math.max(240, root.width - 250)
                        spacing: 8

                        Item { Layout.preferredHeight: 8 }

                        Text {
                            text: "About"
                            color: Theme.text
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                            Layout.leftMargin: 24
                        }
                        Text {
                            text: "Version, license, and copyright for this build of Shammy."
                            color: Theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.leftMargin: 24
                            Layout.rightMargin: 24
                            radius: 12
                            color: Theme.panel
                            implicitHeight: aboutCol.height + 24
                            ColumnLayout {
                                id: aboutCol
                                x: 16
                                y: 12
                                width: parent.width - 32
                                spacing: 10
                                Text {
                                    textFormat: Text.StyledText
                                    text: "<font color=\"#22c55e\">☘</font> Shammy"
                                    color: Theme.text
                                    font.pixelSize: 16
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    text: "Version " + Qt.application.version
                                    color: Theme.text
                                    font.pixelSize: 14
                                }
                                Text {
                                    text: "MIT License"
                                    color: Theme.muted
                                    font.pixelSize: 13
                                }
                                Text {
                                    text: "Copyright (c) 2026 Shammy contributors"
                                    color: Theme.muted
                                    font.pixelSize: 13
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                            }
                        }

                        Item { Layout.preferredHeight: 20 }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.hairline
        }
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 56
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.rightMargin: 20
                spacing: 10
                Rectangle {
                    width: closeLab.implicitWidth + 28
                    height: 34
                    radius: 8
                    color: closeHover.containsMouse ? Theme.hover : "transparent"
                    border.color: Theme.border
                    Text {
                        id: closeLab
                        anchors.centerIn: parent
                        text: "Close"
                        color: Theme.text
                        font.pixelSize: 13
                    }
                    MouseArea {
                        id: closeHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.close()
                    }
                }
                Rectangle {
                    width: saveLab.implicitWidth + 28
                    height: 34
                    radius: 8
                    color: Theme.text
                    Text {
                        id: saveLab
                        anchors.centerIn: parent
                        text: "Save"
                        color: Theme.bg
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            // This Save button is a MouseArea and doesn't take
                            // keyboard focus, so a field still being edited would
                            // never fire editingFinished and its edit (e.g. a
                            // changed backend URL) would be dropped. Steal focus
                            // first to commit it, then save.
                            parent.forceActiveFocus()
                            saveDraft()
                        }
                    }
                }
            }
        }
    }
}
