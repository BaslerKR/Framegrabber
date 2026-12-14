// Framegrabber full device panel (playgroundPanelContract 2, #910 Phase 4d).
//
// Thin package composition over the Host-owned standard panel: the
// bridge-aware layout, models and intents live in the linked
// Playground.DevicePanel 1.0 module (DevicePanelAdapter +
// HierarchicalPanel); this file only binds the container's `devicePanel`
// bridge and the package fallback title. The loaded applet and MCF
// values are not exposed by the bridge (they stay behind the
// `framegrabber.state` observe tool), so the package-declared
// `framegrabber.*` actions render in the generic declared-actions row
// instead of a configuration bar with invented values. Prompts, faults,
// failures and active operations are Host safety-frame surfaces and are
// never rendered here.
import QtQuick
import Playground.DevicePanel 1.0

Item {
    id: root
    objectName: "devicePanelRoot"
    readonly property int playgroundPanelContract: 2

    HierarchicalPanel {
        anchors.fill: parent
        bridge: devicePanel
        fallbackTitle: qsTr("Frame Grabber")
        inventoryDetailMode: "adjacent"
    }
}
