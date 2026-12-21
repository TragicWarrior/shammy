import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Offered when the chat's llama.cpp server has no free slot and other enabled
// servers list the same model with one free. Dismissing sends on the busy
// server, which queues the request.
Popup {
    id: root
    modal: true
    anchors.centerIn: Overlay.overlay
    width: 480
    padding: 16
    visible: chat.backendSuggestOpen
    closePolicy: Popup.NoAutoClose
    background: Rectangle {
        color: Theme.sidebar
        radius: 16
        border.color: Theme.border
    }

    ColumnLayout {
        width: parent.width
        spacing: 10
        Text {
            text: "No free slot on " + chat.backendSuggestBusy
            color: Theme.text
            font.pixelSize: 16
            font.bold: true
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
        Text {
            text: "These servers run the same model and have a free slot. Send this turn there — the chat stays on it — or send anyway and let the busy server queue the request."
            color: Theme.muted
            font.pixelSize: 13
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
        Repeater {
            model: chat.backendSuggestOptions
            Button {
                text: modelData.label ?? modelData.backendId
                onClicked: chat.chooseBackendSuggestion(modelData.backendId)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: "Send anyway"; onClicked: chat.dismissBackendSuggestion() }
        }
    }
}