// Framegrabber full device panel (playgroundPanelContract 2, #910 Phase 4d).
//
// Package composition over the Host-owned standard panel: the
// bridge-aware layout, models and intents live in the linked
// Playground.DevicePanel 1.0 module (DevicePanelAdapter +
// HierarchicalPanel). The loaded applet and MCF state arrives through
// the bridge `observations` map (`applet` and `configuration`
// entries published by the module's IDeviceObservationControl), so
// the package renders its compact Configuration card in the
// `deviceSections` slot with the generic observations strip hidden
// (`showObservations: false`) and the five configuration actions
// moved out of the header row (`excludedDeclaredActionIds`); only
// `framegrabber.cameras-refresh` stays in the generic
// declared-actions row. Prompts, faults, failures and active
// operations are Host safety-frame surfaces and are never rendered
// here.
import QtQuick
import QtQuick.Controls.Basic as Controls
import QtQuick.Layouts
import Playground.DevicePanel 1.0
import Playground.UI 1.0 as Ui

Item {
    id: root
    objectName: "devicePanelRoot"
    readonly property int playgroundPanelContract: 2

    readonly property var panelBridge: devicePanel
    readonly property var observationsNow: root.panelBridge && root.panelBridge.observations
        ? root.panelBridge.observations : ({})
    readonly property var actionsNow: root.panelBridge && root.panelBridge.actions
        ? root.panelBridge.actions : ({})
    readonly property var appletObs: root.observationsNow["applet"]
        ? root.observationsNow["applet"] : null
    readonly property var mcfObs: root.observationsNow["configuration"]
        ? root.observationsNow["configuration"] : null

    readonly property var appletActionIds: [
        "framegrabber.applets-refresh", "framegrabber.applet-load",
        "framegrabber.applet-load-file"]
    readonly property var mcfActionIds: [
        "framegrabber.configuration-load", "framegrabber.configuration-save"]

    function baseName(pathText) {
        var text = pathText ? String(pathText) : "";
        var cut = Math.max(text.lastIndexOf("/"), text.lastIndexOf("\\"));
        return cut >= 0 ? text.slice(cut + 1) : text;
    }

    function observationValue(obs) {
        return obs && obs.value !== undefined && obs.value !== null
            ? String(obs.value) : "";
    }

    function appletText() {
        var obs = root.appletObs;
        if (!obs)
            return qsTr("Not loaded");
        if (obs.quality === "unknown")
            return qsTr("Unknown");
        if (obs.source && String(obs.source) !== "")
            return String(obs.source);
        var value = root.observationValue(obs);
        return value !== "" ? root.baseName(value) : qsTr("Not loaded");
    }

    function mcfText() {
        var obs = root.mcfObs;
        if (!obs)
            return qsTr("Not loaded");
        if (obs.quality === "unknown")
            return qsTr("Unknown");
        if (obs.stateLabel && String(obs.stateLabel) === "Not loaded")
            return qsTr("Not loaded");
        var value = root.observationValue(obs);
        return value !== "" ? root.baseName(value) : qsTr("Not loaded");
    }

    // --- card action rows (declared actions present in bridge.actions) ---
    // Same no-delegate-recreation pattern as DevicePanelAdapter: rows
    // update in place while their order is unchanged.

    property var appletActionsModel: ListModel {
    }
    property var mcfActionsModel: ListModel {
    }

    function actionRow(actionId) {
        var entry = root.actionsNow[actionId];
        if (!entry)
            return null;
        var tip = entry.label ? String(entry.label) : actionId;
        if (entry.enabled !== true && entry.reason)
            tip += "\n" + String(entry.reason);
        return {
            "actionId": actionId,
            "icon": entry.icon ? String(entry.icon) : "",
            "glyphSource": "",
            "enabled": entry.enabled === true,
            "checked": entry.checked === true,
            "checkable": entry.isSwitch === true,
            "toolTip": tip,
            "actionObjectName": "devicePanelAction-" + actionId
        };
    }

    function rebuildActionRow(model, ids) {
        var rows = [];
        for (var i = 0; i < ids.length; i++) {
            var row = root.actionRow(ids[i]);
            if (row)
                rows.push(row);
        }
        var sameOrder = model.count === rows.length;
        if (sameOrder) {
            for (var k = 0; k < rows.length; k++) {
                if (model.get(k).actionId !== rows[k].actionId) {
                    sameOrder = false;
                    break;
                }
            }
        }
        if (sameOrder) {
            for (var m = 0; m < rows.length; m++) {
                var currentRow = model.get(m);
                for (var role in rows[m]) {
                    if (currentRow[role] !== rows[m][role])
                        model.setProperty(m, role, rows[m][role]);
                }
            }
            return;
        }
        model.clear();
        for (var j = 0; j < rows.length; j++)
            model.append(rows[j]);
    }

    function rebuildConfigurationActions() {
        root.rebuildActionRow(root.appletActionsModel, root.appletActionIds);
        root.rebuildActionRow(root.mcfActionsModel, root.mcfActionIds);
    }

    onActionsNowChanged: root.rebuildConfigurationActions()
    Component.onCompleted: root.rebuildConfigurationActions()

    HierarchicalPanel {
        id: panel
        anchors.fill: parent
        bridge: root.panelBridge
        fallbackTitle: qsTr("Frame Grabber")
        inventoryDetailMode: "adjacent"
        showObservations: false
        excludedDeclaredActionIds: [
            "framegrabber.applets-refresh", "framegrabber.applet-load",
            "framegrabber.applet-load-file", "framegrabber.configuration-load",
            "framegrabber.configuration-save"]

        Ui.Card {
            objectName: "framegrabberConfigurationCard"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            implicitHeight: configurationColumn.implicitHeight + 2 * verticalInset

            ColumnLayout {
                id: configurationColumn
                anchors.fill: parent
                spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                Ui.Label {
                    objectName: "framegrabberConfigurationHeader"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: qsTr("Configuration")
                    sizeRole: "compact"
                    emphasis: true
                    maximumLineCount: 1
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                    Ui.Label {
                        objectName: "framegrabberAppletLabel"
                        Layout.preferredWidth: 54
                        Layout.minimumWidth: 54
                        Layout.alignment: Qt.AlignVCenter
                        text: qsTr("Applet")
                        inkRole: "secondaryText"
                        sizeRole: "compact"
                        maximumLineCount: 1
                    }

                    Ui.Label {
                        objectName: "framegrabberAppletValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.alignment: Qt.AlignVCenter
                        text: root.appletText()
                        sizeRole: "compact"
                        elide: Text.ElideMiddle
                        maximumLineCount: 1
                        Accessible.name: qsTr("Applet")
                        Accessible.description: root.observationValue(root.appletObs)
                        Controls.ToolTip.text: root.observationValue(root.appletObs)
                        Controls.ToolTip.visible: appletHover.containsMouse
                            && Controls.ToolTip.text !== ""

                        MouseArea {
                            id: appletHover
                            anchors.fill: parent
                            hoverEnabled: true
                        }
                    }

                    Ui.GlyphActionRow {
                        objectName: "framegrabberAppletActions"
                        Layout.alignment: Qt.AlignVCenter
                        model: root.appletActionsModel
                        onTriggered: (id) => panel.adapter.triggerAction(id)
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: Ui.Theme.metrics["SPACE_TIGHT"]

                    Ui.Label {
                        objectName: "framegrabberMcfLabel"
                        Layout.preferredWidth: 54
                        Layout.minimumWidth: 54
                        Layout.alignment: Qt.AlignVCenter
                        text: qsTr("MCF")
                        inkRole: "secondaryText"
                        sizeRole: "compact"
                        maximumLineCount: 1
                    }

                    Ui.Label {
                        objectName: "framegrabberMcfValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.alignment: Qt.AlignVCenter
                        text: root.mcfText()
                        sizeRole: "compact"
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        Accessible.name: qsTr("MCF")
                        Accessible.description: root.observationValue(root.mcfObs)
                        Controls.ToolTip.text: root.observationValue(root.mcfObs)
                        Controls.ToolTip.visible: mcfHover.containsMouse
                            && Controls.ToolTip.text !== ""

                        MouseArea {
                            id: mcfHover
                            anchors.fill: parent
                            hoverEnabled: true
                        }
                    }

                    Ui.Label {
                        objectName: "framegrabberMcfState"
                        Layout.alignment: Qt.AlignVCenter
                        visible: root.mcfObs !== null
                            && root.mcfObs.stateLabel !== undefined
                            && root.mcfObs.stateLabel !== null
                            && String(root.mcfObs.stateLabel) === "Modified"
                        text: qsTr("Modified")
                        inkRole: "warningText"
                        sizeRole: "compact"
                        maximumLineCount: 1
                    }

                    Ui.GlyphActionRow {
                        objectName: "framegrabberMcfActions"
                        Layout.alignment: Qt.AlignVCenter
                        model: root.mcfActionsModel
                        onTriggered: (id) => panel.adapter.triggerAction(id)
                    }
                }
            }
        }
    }
}
