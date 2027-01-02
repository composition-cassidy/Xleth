import QtQuick
import QtQuick.Controls.Basic
import Xleth

Rectangle {
    property alias text: label.text
    color: Theme.uiG0
    Label { id: label; anchors.centerIn: parent; color: Theme.uiInk2; font.pixelSize: 15 }
}
