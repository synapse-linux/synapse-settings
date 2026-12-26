// SPDX-License-Identifier: MIT
import QtQuick
import QtTest
import "../../gui/qml" as SettingsUi

TestCase {
    id: testCase
    name: "NetworkSettingsSection"
    width: 960
    height: 700
    visible: true
    when: windowShown

    function init() { failOnWarning(/.*/) }

    Component {
        id: fakeNetworkAdapterComponent
        QtObject {
            property string status: "ok"
            property bool available: true
            property string managerVersion: "1.52.0"
            property string managerState: "connected-global"
            property string connectivity: "full"
            property bool wirelessEnabled: true
            property bool wirelessHardwareEnabled: true
            property string plannedAction: ""
            property string plannedTargetId: ""
            property bool planRequiresSecret: false
            property bool canApply: false
            property string diagnostic: ""

            property var devices: [
                { id: "dev-000000000001", interface: "enp4s0", kind: "ethernet", state: "activated", activeConnectionId: "conn-000000000001", ipv4: "192.168.1.40/24" },
                { id: "dev-000000000002", interface: "wlan0", kind: "wifi", state: "disconnected", activeConnectionId: null, ipv4: null }
            ]
            property var wifiNetworks: [
                { id: "ap-000000000001", ssid: "SynapseLab-5G", strength: 88, secured: true, active: false, deviceId: "dev-000000000002" }
            ]
            property var profiles: [
                { id: "conn-000000000001", uuid: "u-1", name: "Wired Ethernet", kind: "ethernet", active: true, autoconnect: true },
                { id: "conn-000000000002", uuid: "u-2", name: "Work WireGuard", kind: "wireguard", active: false, autoconnect: false }
            ]

            property int scanCalls: 0
            property var appliedLog: []

            function refresh() { return true }
            function requestScan(devId) { scanCalls += 1; return true }
            function requestPlan(action, targetId) {
                plannedAction = action
                plannedTargetId = targetId
                planRequiresSecret = (action === "connect-wifi")
                canApply = true
                return true
            }
            function requestBoolPlan(action, targetId, value) {
                plannedAction = action
                plannedTargetId = targetId
                planRequiresSecret = false
                canApply = true
                return true
            }
            function confirmApply(secret) {
                appliedLog = appliedLog.concat([{ action: plannedAction, target: plannedTargetId, hasSecret: secret.length > 0 }])
                clearPlan()
                return true
            }
            function clearPlan() {
                plannedAction = ""
                plannedTargetId = ""
                planRequiresSecret = false
                canApply = false
            }
        }
    }

    Component {
        id: sectionComponent
        SettingsUi.NetworkSettingsSection {
            anchors.fill: parent
        }
    }

    function test_scanWifiSecretPlanAndSavedVpnProfile() {
        const fake = createTemporaryObject(fakeNetworkAdapterComponent, testCase)
        verify(fake !== null)
        const view = createTemporaryObject(sectionComponent, testCase, { adapter: fake })
        verify(view !== null)
        waitForRendering(view)

        const scanBtn = findChild(view, "scanButton_dev-000000000002")
        verify(scanBtn !== null)
        scanBtn.clicked()
        compare(fake.scanCalls, 1)

        // Protected Wi-Fi -> plan requires secret -> apply clears passphrase immediately
        const connectApBtn = findChild(view, "connectApButton_ap-000000000001")
        verify(connectApBtn !== null)
        connectApBtn.clicked()
        verify(fake.canApply)
        verify(fake.planRequiresSecret)

        const secretField = findChild(view, "networkSecretField")
        const confirmBtn = findChild(view, "networkConfirmApplyButton")
        verify(secretField !== null)
        verify(confirmBtn !== null)
        verify(!confirmBtn.enabled)

        secretField.text = "super-secret-passphrase"
        verify(confirmBtn.enabled)
        confirmBtn.clicked()

        compare(secretField.text, "")
        compare(fake.appliedLog.length, 1)
        compare(fake.appliedLog[0].action, "connect-wifi")
        compare(fake.appliedLog[0].hasSecret, true)

        // Saved WireGuard profile -> connect plan + confirm
        const connectVpnBtn = findChild(view, "connectProfileButton_conn-000000000002")
        verify(connectVpnBtn !== null)
        connectVpnBtn.clicked()
        verify(fake.canApply)
        verify(!fake.planRequiresSecret)
        confirmBtn.clicked()
        compare(fake.appliedLog.length, 2)
        compare(fake.appliedLog[1].action, "connect-profile")
    }
}
