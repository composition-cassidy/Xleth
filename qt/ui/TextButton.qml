import QtQuick
import QtQuick.Controls.Basic
import Xleth

Button {
    id: button
    property string hint
    implicitHeight: 26
    horizontalPadding: 12
    opacity: enabled ? 1 : 0.45
    background: Rectangle {
        radius: 3
        color: button.down ? Theme.uiG4 : button.hovered ? Qt.lighter(Theme.uiG3, 1.25) : Theme.uiG3
        border { width: button.visualFocus || button.activeFocus ? 2 : 0; color: Theme.uiSelect }
    }
    ToolTip.visible: hovered && hint !== ""
    ToolTip.delay: 600
    ToolTip.text: hint
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
}
