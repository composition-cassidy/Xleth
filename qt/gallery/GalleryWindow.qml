pragma ComponentBehavior: Bound
import QtQuick
import Xleth
import XlethGallery

// Every control in every state. For developers: not part of the app.
Window {
    id: window
    required property Gallery gallery
    readonly property list<string> states: ["live", "hovered", "pressed", "focused", "disabled"]
    width: 1000
    height: 800
    visible: true
    title: "XLETH controls"
    color: Theme.uiG1

    component Words: Text { color: Theme.uiInk2; font { family: "Barlow"; pixelSize: 11 } verticalAlignment: Text.AlignVCenter }

    Row {
        id: bar
        x: 12
        height: 40
        spacing: 6
        Repeater {
            model: window.gallery.themes
            Toggle { required property string modelData; text: modelData; size: Button.Small; anchors.verticalCenter: bar.verticalCenter; on: window.gallery.theme === modelData; onClicked: window.gallery.theme = modelData }
        }
        Button { text: window.gallery.page === 0 ? "200 knobs" : "Every control"; size: Button.Small; anchors.verticalCenter: bar.verticalCenter; onClicked: window.gallery.page = 1 - window.gallery.page }
        Words { text: window.gallery.note; height: bar.height }
    }

    Flickable {
        objectName: "table"
        anchors { fill: parent; topMargin: 40 }
        visible: window.gallery.page === 0
        contentHeight: table.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: table
            Repeater {
                model: window.gallery.rows
                Item {
                    id: row
                    required property int index
                    required property var modelData
                    width: 850
                    height: modelData[2]
                    Words { x: 12; width: 180; height: row.height; text: row.modelData[0] + ": " + row.modelData[1] }
                    Repeater {
                        model: window.states
                        Specimen { required property int index; x: 200 + index * 130; y: 8; row: row.index; mode: index === 0 ? 0 : index + 1 }
                    }
                }
            }
        }
    }

    Loader {
        anchors { fill: parent; topMargin: 40 }
        active: window.gallery.page === 1
        sourceComponent: Grid {
            objectName: "knobs"
            padding: 12
            columns: 17
            Repeater {
                model: 200
                Knob { required property int index; property double own: (index * 37) % 101; label: "Knob " + (index + 1); to: 100; defaultValue: 50; bipolar: index % 3 === 0; unit: "%"; value: own; onChange: v => own = v; onCommit: v => own = v }
            }
        }
    }
}
