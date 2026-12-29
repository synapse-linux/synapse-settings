// SPDX-License-Identifier: MIT
import QtQuick
import QtTest
import "../../gui/qml" as SettingsUi

TestCase {
    id: testCase
    name: "SessionNetworkSection"
    width: 960
    height: 700
    visible: true
    when: windowShown

    function init() { failOnWarning(/.*/) }

    Component {
        id: fakeAdapterComponent
        QtObject {
            property bool kernelEnforced: false
            property string diagnostic: ""
            property int refreshCalls: 0
            property var unassignedSessions: []
            property var profiles: [
                {
                    id: "direct",
                    kind: "direct",
                    label: "Direct Host",
                    failClosed: true,
                    availability: "connected",
                    reason: "ok",
                    isolationMechanism: "direct-host"
                },
                {
                    id: "corp-vpn",
                    kind: "vpn",
                    label: "Work WireGuard",
                    failClosed: true,
                    availability: "connected",
                    reason: "ok",
                    isolationMechanism: "interface-bind-guard"
                },
                {
                    id: "tb-desk",
                    kind: "thunderbolt",
                    label: "Desk Thunderbolt",
                    failClosed: true,
                    availability: "connected",
                    reason: "ok",
                    isolationMechanism: "interface-bind-guard"
                },
                {
                    id: "tor-main",
                    kind: "tor",
                    label: "Tor Isolated",
                    failClosed: true,
                    availability: "connected",
                    reason: "ok",
                    isolationMechanism: "process-socks5h-rfc1929"
                }
            ]
            property var sessions: [
                {
                    sessionId: "shell-work",
                    windowId: "win-1",
                    profileId: "corp-vpn",
                    profileKind: "vpn",
                    availability: "connected",
                    admitted: true,
                    reason: "ok",
                    rfc1929UserHash: ""
                },
                {
                    sessionId: "shell-tor",
                    windowId: "win-2",
                    profileId: "tor-main",
                    profileKind: "tor",
                    availability: "connected",
                    admitted: true,
                    reason: "ok",
                    rfc1929UserHash: "rfc1929-aabbccddeeff"
                },
                {
                    sessionId: "shell-vpn-down",
                    windowId: "win-3",
                    profileId: "vpn-down",
                    profileKind: "vpn",
                    availability: "disconnected",
                    admitted: false,
                    reason: "vpn-not-connected",
                    rfc1929UserHash: ""
                }
            ]
            property var vpnServices: []
            property var thunderboltInterfaces: []
            property var wlanInterfaces: [
                { interface: "wlan0", role: "primary", operstate: "up", availability: "connected" },
                { interface: "wlan1", role: "secondary", operstate: "up", availability: "connected" }
            ]
            property var torEndpoints: []
            property var pinnedWlanProfiles: []

            function refresh() {
                refreshCalls += 1
                return true
            }

            function addWlanProfile(id, label, iface, gw) {
                pinnedWlanProfiles = pinnedWlanProfiles.concat([{ id: id, iface: iface }])
                return true
            }

            function unassignSession(sid) {
                unassignedSessions = unassignedSessions.concat([sid])
                return true
            }

            function checkDestination(sid, host, port) {
                if (sid === "shell-tor" && host.endsWith(".onion")) {
                    return { admitted: true, reason: "ok", dnsMode: "socks5h-remote-atyp03" }
                }
                if (sid === "shell-tor" && host === "192.168.1.1") {
                    return { admitted: false, reason: "tor-local-destination-blocked", dnsMode: "socks5h-remote-atyp03" }
                }
                return { admitted: false, reason: "onion-requires-tor-profile", dnsMode: "system" }
            }
        }
    }

    Component {
        id: sectionComponent
        SettingsUi.SessionNetworkSection {
            anchors.fill: parent
        }
    }

    function test_rendersParallelSessionsFailClosedAndDestCheck() {
        const fake = createTemporaryObject(fakeAdapterComponent, testCase)
        verify(fake !== null)
        const view = createTemporaryObject(sectionComponent, testCase, { adapter: fake })
        verify(view !== null)
        waitForRendering(view)

        const scopeText = findChild(view, "sessionNetworkIsolationScope")
        verify(scopeText !== null)
        verify(scopeText.text.indexOf("Phase 1") >= 0)

        const workCard = findChild(view, "sessionCard_shell-work")
        const torCard = findChild(view, "sessionCard_shell-tor")
        const downCard = findChild(view, "sessionCard_shell-vpn-down")
        verify(workCard !== null)
        verify(torCard !== null)
        verify(downCard !== null)

        const refreshBtn = findChild(view, "sessionNetworkRefreshButton")
        verify(refreshBtn !== null)
        refreshBtn.clicked()
        compare(fake.refreshCalls, 1)

        const unassignBtn = findChild(view, "unassignButton_shell-work")
        verify(unassignBtn !== null)
        unassignBtn.clicked()
        compare(fake.unassignedSessions.length, 1)
        compare(fake.unassignedSessions[0], "shell-work")

        // Verify .onion admission and LAN block via destination checker
        view.selectedCheckSession = "shell-tor"
        view.checkHostInput = "synapseexample.onion"
        view.runDestinationCheck()
        const resultLabel = findChild(view, "destCheckResultLabel")
        verify(resultLabel !== null)
        verify(resultLabel.text.indexOf("ADMITTED") >= 0)
        verify(resultLabel.text.indexOf("socks5h-remote-atyp03") >= 0)

        view.checkHostInput = "192.168.1.1"
        view.runDestinationCheck()
        verify(resultLabel.text.indexOf("BLOCKED") >= 0)
        verify(resultLabel.text.indexOf("tor-local-destination-blocked") >= 0)

        const pinWlan1Btn = findChild(view, "pinWlanProfileButton_wlan1")
        verify(pinWlan1Btn !== null)
        pinWlan1Btn.clicked()
        compare(fake.pinnedWlanProfiles.length, 1)
        compare(fake.pinnedWlanProfiles[0].iface, "wlan1")
    }
}
