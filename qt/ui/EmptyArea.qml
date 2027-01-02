import QtQuick
import QtQuick.Controls.Basic
import Xleth

Rectangle {
    property alias text: label.text
    color: Theme.ground
    Label { id: label; anchors.centerIn: parent; color: Theme.mutedText; font.pixelSize: 15 }
}
