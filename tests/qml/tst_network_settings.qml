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
            property int wifiDeviceCount: 1
            property int connectedWifiCount: 0
            property bool virtualStaActive: false
            property bool dualWlanPersisted: false
            property string plannedAction: ""
            property string plannedTargetId: ""
            property string plannedDeviceId: ""
            property bool planRequiresSecret: false
            property bool canApply: false
            property string diagnostic: ""

            property var devices: [
                { id: "dev-000000000001", interface: "enp4s0", kind: "ethernet", state: "activated", activeConnectionId: "conn-000000000001", ipv4: "192.168.1.40/24", role: null },
                { id: "dev-000000000002", interface: "wlan0", kind: "wifi", state: "disconnected", activeConnectionId: null, ipv4: null, role: "primary" }
            ]
            property var wifiNetworks: [
                { id: "ap-000000000001", ssid: "SynapseLab-5G", strength: 88, secured: true, active: false, deviceId: "dev-000000000002", interface: "wlan0" }
            ]
            property var profiles: [
                { id: "conn-000000000001", uuid: "u-1", name: "Wired Ethernet", kind: "ethernet", active: true, autoconnect: true },
                { id: "conn-000000000002", uuid: "u-2", name: "Work WireGuard", kind: "wireguard", active: false, autoconnect: false },
                { id: "conn-000000000003", uuid: "u-3", name: "Secondary Wi-Fi", kind: "wifi", active: false, autoconnect: false }
            ]

            property int scanCalls: 0
            property var appliedLog: []

            function refresh() { return true }
            function requestScan(devId) { scanCalls += 1; return true }
            function requestPlan(action, targetId) {
                plannedAction = action
                plannedTargetId = targetId
                plannedDeviceId = ""
                planRequiresSecret = (action === "connect-wifi")
                canApply = true
                return true
            }
            function requestPlanOnDevice(action, targetId, devId) {
                plannedAction = action
                plannedTargetId = targetId
                plannedDeviceId = devId
                planRequiresSecret = false
                canApply = true
                return true
            }
            function requestBoolPlan(action, targetId, value) {
                plannedAction = action
                plannedTargetId = targetId
                plannedDeviceId = ""
                planRequiresSecret = false
                canApply = true
                return true
            }
            function confirmApply(secret) {
                appliedLog = appliedLog.concat([{
                    action: plannedAction,
                    target: plannedTargetId,
                    device: plannedDeviceId,
                    hasSecret: secret.length > 0
                }])
                if (plannedAction === "dual-wlan-toggle") {
                    virtualStaActive = true
                    wifiDeviceCount = 2
                    devices = [
                        { id: "dev-000000000001", interface: "enp4s0", kind: "ethernet", state: "activated", activeConnectionId: "conn-000000000001", ipv4: "192.168.1.40/24", role: null },
                        { id: "dev-000000000002", interface: "wlan0", kind: "wifi", state: "activated", activeConnectionId: null, ipv4: "192.168.1.50/24", role: "primary" },
                        { id: "dev-000000000003", interface: "wlan1", kind: "wifi", state: "disconnected", activeConnectionId: null, ipv4: null, role: "secondary" }
                    ]
                }
                clearPlan()
                return true
            }
            function clearPlan() {
                plannedAction = ""
                plannedTargetId = ""
                plannedDeviceId = ""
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

        // Enable Dual-WLAN -> reveals per-WLAN connect buttons for saved Wi-Fi profile
        const dualBtn = findChild(view, "dualWlanToggleButton")
        verify(dualBtn !== null)
        dualBtn.clicked()
        verify(fake.canApply)
        confirmBtn.clicked()
        compare(fake.wifiDeviceCount, 2)

        const connectWlan1Btn = findChild(view, "connectProfileOn_conn-000000000003_wlan1")
        verify(connectWlan1Btn !== null)
        connectWlan1Btn.clicked()
        verify(fake.canApply)
        confirmBtn.clicked()
        compare(fake.appliedLog.length, 4)
        compare(fake.appliedLog[3].action, "connect-profile")
        compare(fake.appliedLog[3].device, "dev-000000000003")
    }
}
