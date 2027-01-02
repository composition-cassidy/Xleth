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
        color: button.down ? Theme.divider : button.hovered ? Qt.lighter(Theme.control, 1.25) : Theme.control
        border { width: button.visualFocus || button.activeFocus ? 2 : 0; color: Theme.accent }
    }
    ToolTip.visible: hovered && hint !== ""
    ToolTip.delay: 600
    ToolTip.text: hint
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
}
