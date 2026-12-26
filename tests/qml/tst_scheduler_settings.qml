// SPDX-License-Identifier: MIT
import QtQuick
import QtTest
import "../../gui/qml" as SettingsUi

TestCase {
    id: testCase
    name: "SchedulerSettingsSection"
    width: 960
    height: 640
    visible: true
    when: windowShown

    function init() { failOnWarning(/.*/) }

    Component {
        id: fakeSchedulerAdapter
        QtObject {
            property string status: "ok"
            property string kernelRelease: "6.19.2-cachyos"
            property string kernelLayerId: "kernel.cachyos.bore"
            property string kernelVariant: "cachyos-bore"
            property bool schedExtSupported: true
            property string schedExtState: "enabled"
            property string activeOps: "bpfland"
            property bool scxLoaderAvailable: true
            property string activePreset: "balanced"
            property var availableSchedulers: ["scx_bpfland", "scx_lavd", "scx_rusty"]
            property string plannedPreset: ""
            property bool canApply: false
            property string diagnostic: ""

            property var appliedPresets: []

            function refresh() { return true }
            function requestPlan(preset) {
                plannedPreset = preset
                canApply = true
                return true
            }
            function confirmApply() {
                appliedPresets = appliedPresets.concat([plannedPreset])
                activePreset = plannedPreset
                clearPlan()
                return true
            }
            function clearPlan() {
                plannedPreset = ""
                canApply = false
            }
        }
    }

    Component {
        id: sectionComponent
        SettingsUi.SchedulerSettingsSection {
            anchors.fill: parent
        }
    }

    function test_planAndConfirmSchedulerPreset() {
        const fake = createTemporaryObject(fakeSchedulerAdapter, testCase)
        verify(fake !== null)
        const view = createTemporaryObject(sectionComponent, testCase, { adapter: fake })
        verify(view !== null)
        waitForRendering(view)

        const selectLowLat = findChild(view, "schedulerSelectButton_lowlatency")
        verify(selectLowLat !== null)
        verify(selectLowLat.enabled)
        selectLowLat.clicked()
        verify(fake.canApply)
        compare(fake.plannedPreset, "lowlatency")

        const confirmBtn = findChild(view, "schedulerConfirmApplyButton")
        verify(confirmBtn !== null)
        confirmBtn.clicked()
        compare(fake.appliedPresets.length, 1)
        compare(fake.appliedPresets[0], "lowlatency")
        compare(fake.activePreset, "lowlatency")
    }
}
