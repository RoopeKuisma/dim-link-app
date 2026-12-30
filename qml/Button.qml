// SPDX-License-Identifier: MIT
import QtQuick 2.0

Rectangle {
    id: button
    property string label
    property color base: "#202b3a"
    property color textColor: "#ffffff"
    property bool enabled: true
    signal tapped()

    width: 310
    height: 76
    radius: 10
    opacity: enabled ? 1.0 : 0.55
    color: area.pressed && enabled ? Qt.darker(base, 1.35) : base

    Text {
        anchors.centerIn: parent
        text: button.label
        color: button.textColor
        font.pixelSize: Math.round(button.height * 0.33)
        font.bold: true
    }
    MouseArea {
        id: area
        anchors.fill: parent
        onClicked: if (button.enabled) button.tapped()
    }
}
