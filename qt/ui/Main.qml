import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Xleth

ApplicationWindow {
    id: window
    required property App app
    readonly property Project project: app.project
    readonly property bool open: project.state === Project.Open
    property real previewHeight: height * 0.5

    width: 1600
    height: 900
    minimumWidth: 760
    minimumHeight: 480
    visible: true
    title: project.name === "" ? "XLETH" : project.name + (project.dirty ? "*" : "") + " - XLETH"
    color: Theme.uiG4
    font { family: "Barlow"; pixelSize: 13; weight: Font.Medium }
    palette {
        window: Theme.uiG1; windowText: Theme.uiInk; text: Theme.uiInk
        button: Theme.uiG3; buttonText: Theme.uiInk; brightText: Theme.uiInk
        mid: Theme.uiG4; midlight: Theme.uiG4; dark: Theme.uiSelect; light: Theme.uiG4
        base: Theme.uiG0; highlight: Theme.uiSelect; highlightedText: Theme.uiG0
    }

    onClosing: close => close.accepted = app.close()
    Binding { target: project; property: "pictureVisible"; value: window.visibility !== Window.Minimized && window.visibility !== Window.Hidden }
    FrameAnimation { running: project.playing; onTriggered: project.tick() }
    FolderDialog { id: chooser; title: "Open an XLETH project folder"; onAccepted: app.open(selectedFolder) }

    ColumnLayout {
        anchors.fill: parent
        spacing: 1

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 39  // 40 with the line under it, so that the picture starts on a whole screen pixel at 125% and 150%
            color: Theme.uiG1
            RowLayout {
                anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
                spacing: 6
                Button { text: "Open..."; enabled: project.state !== Project.Opening; onClicked: chooser.open() }
                Button { objectName: "save"; text: "Save"; enabled: window.open; hint: "Ctrl+S"; onClicked: app.save() }
                Button { objectName: "undo"; text: "Undo"; enabled: window.open && project.canUndo; hint: "Ctrl+Z"; onClicked: project.undo() }
                Button { text: "Redo"; enabled: window.open && project.canRedo; hint: "Ctrl+Shift+Z or Ctrl+Y"; onClicked: project.redo() }
                Item { Layout.fillWidth: true }
                Button { text: "Stop"; enabled: window.open; hint: "Home"; onClicked: project.stopPlaying() }
                Button { objectName: "play"; text: project.playing ? "Pause" : "Play"; enabled: window.open; hint: "Space"; onClicked: project.togglePlaying(); Layout.minimumWidth: 64 }
                Label { text: project.time; font { pixelSize: 15; features: ({ "tnum": 1 }) } Layout.minimumWidth: 150 }
                Item { Layout.fillWidth: true }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: window.previewHeight + strip.height
            Layout.fillHeight: false
            spacing: 1
            EmptyArea { text: "Browser"; Layout.preferredWidth: 240; Layout.fillHeight: true }
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: Theme.uiG0
                Item {
                    anchors { fill: parent; bottomMargin: strip.height }
                    Preview { objectName: "preview"; project: window.project; Accessible.name: "Preview" }
                }
                Rectangle {
                    objectName: "cover"
                    anchors { fill: parent; bottomMargin: strip.height }
                    visible: !window.open
                    color: Qt.alpha(Theme.uiG0, 0.8)
                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(parent.width - 32, 560)
                        spacing: 12
                        Label { text: project.status; font.pixelSize: 15; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; Layout.fillWidth: true }
                        Button { objectName: "restart"; text: "Restart the engine"; visible: project.state === Project.Stopped; onClicked: project.restart(); Layout.alignment: Qt.AlignHCenter }
                        Button { text: "Open a project..."; visible: project.state === Project.Empty; onClicked: chooser.open(); Layout.alignment: Qt.AlignHCenter }
                    }
                }
                Basic.Slider {  // the position in the song, until there is a timeline
                    id: strip
                    objectName: "strip"
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                    enabled: window.open
                    to: Math.max(project.length, 1)
                    value: project.beat
                    onMoved: project.seek(value)
                    Accessible.name: "Play position"
                }
            }
        }
        EmptyArea { text: "Timeline"; Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredHeight: 3 }
        EmptyArea { text: "Mixer"; Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredHeight: 2 }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Math.max(26, note.implicitHeight + 8)
            color: Theme.uiG1
            Label {
                id: note
                objectName: "note"
                anchors { left: parent.left; right: parent.right; margins: 10; verticalCenter: parent.verticalCenter }
                text: app.note
                color: app.noteIsError ? Theme.uiRecText : Theme.uiInk2
                wrapMode: Text.Wrap
                Accessible.role: app.noteIsError ? Accessible.AlertMessage : Accessible.StaticText
                TapHandler { onTapped: app.dismissNote() }
            }
        }
    }

    Dialog {
        objectName: "question"
        anchors.centerIn: parent
        width: Math.min(parent.width - 32, 460)
        modal: true
        focus: true
        visible: app.asking
        closePolicy: Popup.NoAutoClose
        background: Rectangle { color: Theme.uiG1; border.color: Theme.uiG4; radius: 4 }
        contentItem: ColumnLayout {
            spacing: 10
            Label { text: app.question; font { pixelSize: 15; weight: Font.DemiBold } wrapMode: Text.Wrap; Layout.fillWidth: true; Accessible.role: Accessible.AlertMessage }
            Label { text: app.detail; color: Theme.uiInk2; wrapMode: Text.Wrap; Layout.fillWidth: true }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Layout.topMargin: 6
                spacing: 8
                Repeater {
                    model: app.answers
                    Button { required property int index; required property string modelData; text: modelData; focus: index === app.enterAnswer; onClicked: app.answer(index) }
                }
            }
        }
    }
}
