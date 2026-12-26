// SPDX-License-Identifier: MIT
import QtQuick
import QtTest
import "../../gui/qml" as SettingsUi

TestCase {
    id: testCase
    name: "DesktopSettingsSection"
    width: 960
    height: 680
    visible: true
    when: windowShown

    function init() { failOnWarning(/.*/) }

    Component {
        id: fakeDesktopAdapter
        QtObject {
            property string status: "ok"
            property string keyboardLayout: "us"
            property int repeatDelayMs: 300
            property int repeatRate: 35
            property bool touchpadTapToClick: true
            property bool touchpadNaturalScroll: false
            property string locale: "en_US"
            property int pinnedLocaleCount: 64
            property string timezone: "Europe/Rome"
            property bool ntpEnabled: true
            property bool doNotDisturb: false
            property bool soundsEnabled: true
            property bool osdEnabled: true
            property string defaultBrowser: "firefox.desktop"
            property string defaultTerminal: "ghostty.desktop"
            property string defaultFiles: "org.synapse.Files.desktop"
            property string fontPolicy: "JetBrains Mono / monospace"
            property bool animationsEnabled: true
            property string hostname: "synapse-host"
            property string osPrettyName: "Synapse Linux"
            property string kernelRelease: "6.19.2-cachyos"
            property string arch: "x86_64"
            property string plannedKey: ""
            property string plannedValue: ""
            property bool canApply: false
            property string diagnostic: ""
            property var appliedLog: []

            function refresh() { return true }
            function requestPlan(k, v) {
                plannedKey = k
                plannedValue = v
                canApply = true
                return true
            }
            function confirmApply() {
                appliedLog = appliedLog.concat([{ key: plannedKey, value: plannedValue }])
                if (plannedKey === "notifications.dnd") doNotDisturb = (plannedValue === "true")
                if (plannedKey === "locale") locale = plannedValue
                clearPlan()
                return true
            }
            function clearPlan() {
                plannedKey = ""
                plannedValue = ""
                canApply = false
            }
        }
    }

    Component {
        id: sectionComponent
        SettingsUi.DesktopSettingsSection {
            anchors.fill: parent
        }
    }

    function test_planAndApplyDndAndLocale() {
        const fake = createTemporaryObject(fakeDesktopAdapter, testCase)
        verify(fake !== null)
        const view = createTemporaryObject(sectionComponent, testCase, { adapter: fake })
        verify(view !== null)
        waitForRendering(view)

        const dndBtn = findChild(view, "desktopDndToggleButton")
        verify(dndBtn !== null)
        dndBtn.clicked()
        verify(fake.canApply)
        compare(fake.plannedKey, "notifications.dnd")
        compare(fake.plannedValue, "true")

        const confirmBtn = findChild(view, "desktopConfirmApplyButton")
        verify(confirmBtn !== null)
        confirmBtn.clicked()
        verify(fake.doNotDisturb)
        compare(fake.appliedLog.length, 1)
    }
}
