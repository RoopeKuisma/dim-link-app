// SPDX-License-Identifier: MIT
// DIM Link v0.2.2 — Strict-Live Sensus IHU 3.2 <-> 12.3" DIM + Multi-Packet Raw-0x8001 DoIP
import QtQuick 2.0

Item {
    id: root
    width: 768
    height: 1024

    // Host placement
    property int placeX: 0
    property int placeY: 0
    property int placeWidth: 768
    property int placeHeight: 1024
    property int banner: 0
    property int full: 1

    // Controls & link status pushed by host.cpp
    property int page: 0
    property int demoMode: 0
    property int mediaFocus: 1
    property int mediaOwned: 0
    property int dimHudOverlay: 0
    property int shcoreOk: 0
    property int carstatOk: 0
    property int dimConnected: 0
    property int dimHudActive: 0
    property int probeState: 0
    property int probeSnapCnt: 0
    property int vcmExpState: 0
    property int rawDoipState: 0
    property int rawDoipRxCnt: 0
    property int rawDoipSa: 0
    property int udpRxCnt: 0

    // Live SHCORE + QtVictoriaIF + Raw-0x8001 DoIP + UDP Bridge Telemetry (-9999 = unset -> "--")
    property int rpm: -9999
    property int torqueNm: -9999
    property int peakTorqueNm: 0
    property int shaftRaw: -9999
    property int inDrive: 0
    property int speedKmh: -9999
    property int headingDeg10: -9999
    property int accelMg: 0
    property int rangeKm: -9999
    property int rangeUnit: 0
    property int fuelNowRaw: -9999
    property int fuelAvgRaw: -9999
    property int speedAvgKmh: -9999
    property int climateRaw: -9999
    property int coolantC: -9999
    property int oilTempC: -9999
    property int boostBarX100: -9999
    property int hvSocX10: -9999
    property int gear: -9999
    property int dimOdoKm: -9999
    property int batt12vMv: -9999
    property int dimSelCnt: 0
    property int markerCnt: 0

    signal wantsFullScreen()
    signal wantsPage()
    signal wantsMedia()
    signal wantsHud()
    signal wantsDemo()
    signal wantsMarker()
    signal wantsProbe()
    signal wantsVcmExp()

    function isSet(v) {
        return v > -9000;
    }

    function pageTitle() {
        if (page === 0) return "1/4  POWERTRAIN (66 Hz SHCORE)";
        if (page === 1) return "2/4  SPEED, RANGE & G-FORCE";
        if (page === 2) return "3/4  CABIN, DOORS & TYRES";
        return "4/4  VCM DOIP 0x22 & UDP BRIDGE";
    }

    function fmtRpm() {
        return isSet(rpm) ? (rpm + " RPM") : "-- RPM";
    }

    function fmtTorque() {
        return isSet(torqueNm) ? (torqueNm + " Nm") : "-- Nm";
    }

    function fmtSpeed() {
        return isSet(speedKmh) ? (speedKmh + " km/h") : "-- km/h";
    }

    function fmtRange() {
        if (!isSet(rangeKm)) return "-- km";
        return rangeKm + (rangeUnit === 1 ? " mi" : " km");
    }

    function fmtGearDrive() {
        if (gear >= 1 && gear <= 8) return "Gear: D" + gear;
        return "Drive: " + (inDrive ? "ACTIVE (D)" : "PARK / NEUTRAL");
    }

    function fmtHeading() {
        if (!isSet(headingDeg10)) return "--\u00b0";
        var deg = Math.round(headingDeg10 / 10);
        var dirs = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];
        var idx = Math.floor(((deg + 22) % 360) / 45);
        return deg + "\u00b0 " + dirs[idx];
    }

    function fmtSignedG() {
        var s = accelMg >= 0 ? "+" : "-";
        var a = accelMg >= 0 ? accelMg : -accelMg;
        var whole = Math.floor(a / 1000);
        var hund = Math.floor((a % 1000) / 10);
        return s + whole + "." + (hund < 10 ? "0" + hund : hund) + " G";
    }

    function fmtExtBoost() {
        if (!isSet(boostBarX100)) return "-- bar";
        var s = boostBarX100 >= 0 ? "+" : "-";
        var a = boostBarX100 >= 0 ? boostBarX100 : -boostBarX100;
        var whole = Math.floor(a / 100);
        var frac = a % 100;
        return s + whole + "." + (frac < 10 ? "0" + frac : frac) + " bar";
    }

    function fmtExtTemps() {
        var c = isSet(coolantC) ? (coolantC + "\u00b0C") : "--";
        var o = isSet(oilTempC) ? (oilTempC + "\u00b0C") : "--";
        return "Clt " + c + "  \u2022  Oil " + o;
    }

    function fmtHvAndBoost() {
        var b = fmtExtBoost();
        var hv = isSet(hvSocX10) ? (Math.round(hvSocX10 / 10) + "%") : "--%";
        return b + "  \u2022  HV " + hv;
    }

    function fmt12vAndOdo() {
        var v12 = "--V";
        if (isSet(batt12vMv)) {
            var tenths = Math.round(batt12vMv / 100);
            v12 = Math.floor(tenths / 10) + "." + (tenths % 10) + "V";
        }
        var odo = isSet(dimOdoKm) ? (dimOdoKm + " km") : "-- km";
        return "12V: " + v12 + "  |  DIM Odo: " + odo;
    }

    function doipStatusLine() {
        if (rawDoipState === 2) return "VCM 0x8001: LIVE (" + rawDoipRxCnt + " pkts)";
        if (rawDoipState === 1) return "VCM 0x8002 ACK (awaiting 0x62)";
        if (udpRxCnt > 0) return "UDP :55555 LIVE (" + udpRxCnt + " pkts)";
        if (rawDoipState === 0) return "VCM 0x8001: Probing\u2026";
        return "VCM 0x8001: Idle / Tap Check";
    }

    function linkSummary() {
        var s1 = shcoreOk === 1 ? "SHCORE:66Hz" : (demoMode ? "SHCORE:DEMO" : "SHCORE:WAIT");
        var s2 = carstatOk > 0 ? "CARSTAT:LIVE" : "CARSTAT:SIM";
        var s3 = mediaOwned ? "MEDIA:ACTIVE" : (mediaFocus ? "MEDIA:REQ" : "MEDIA:RADIO");
        var s4 = rawDoipState === 2 ? ("DOIP:LIVE(" + rawDoipRxCnt + ")") : (rawDoipState === 1 ? "DOIP:ACK8002" : ("DIM:" + (dimConnected ? "BOUND" : "SIM")));
        return s1 + " \u2022 " + s2 + " \u2022 " + s3 + " \u2022 " + s4;
    }

    function probeLabel() {
        if (probeState === 1) return "Dumping SHCORE\u2026";
        if (probeState === 2) return "USB Saved (#" + probeSnapCnt + ")";
        if (probeState === 3) return "Saved Local (#" + probeSnapCnt + ")";
        return "Dump SHCORE -> USB";
    }

    function vcmExpLabel() {
        if (vcmExpState === 1) return "Running Multi-Packet VCM DoIP Check\u2026";
        if (vcmExpState === 2) return "VCM Breakthrough: UDS 0x62 LIVE! (Saved USB)";
        if (vcmExpState === 3) return "VCM Trace Saved -> vcm_experiment.txt";
        if (vcmExpState === 4) return "Refused: Shift to Park (P) First!";
        if (vcmExpState === 5) return "VCM Check Error (See vcm_experiment.txt)";
        return "Run Parked VCM Multi-Packet DoIP Check -> USB";
    }

    function clampW(pct, maxW) {
        if (pct < 0.04) pct = 0.04;
        if (pct > 1.0) pct = 1.0;
        return Math.round(pct * maxW);
    }

    // Sensus Tile Top Banner
    Rectangle {
        x: root.placeX; y: root.placeY - root.banner
        width: root.placeWidth; height: root.banner
        visible: root.banner > 0
        color: "#0a1018"
        Image {
            id: logo
            x: 26; width: 54; height: 54
            anchors.verticalCenter: parent.verticalCenter
            source: "../mini.png"
            fillMode: Image.PreserveAspectFit
        }
        Column {
            anchors.left: logo.right; anchors.leftMargin: 18; anchors.verticalCenter: parent.verticalCenter
            Text { text: "DIM Link v0.2.2"; color: "#ffffff"; font.pixelSize: 38; font.bold: true }
            Text {
                text: root.fmtRpm() + "  \u2022  " + root.fmtTorque() + "  \u2022  " + (root.isSet(root.coolantC) ? ("Clt " + root.coolantC + "\u00b0C") : root.fmtSpeed()) + "  \u2022  DTE " + root.fmtRange()
                color: "#34d0eb"; font.pixelSize: 22
            }
        }
    }

    // Main Content Area
    Rectangle {
        x: root.placeX; y: root.placeY
        width: root.placeWidth; height: root.placeHeight
        color: "#0a1018"
        clip: true

        Flickable {
            id: flick
            anchors.fill: parent
            contentWidth: width
            contentHeight: col.height + 28
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick

            Column {
                id: col
                x: 22; y: 10
                width: flick.width - 44
                spacing: 8

                // Header + Full Screen button
                Row {
                    width: col.width; spacing: 12
                    Column {
                        width: root.full ? col.width : (col.width - 196)
                        Text { objectName: "pageTitleText"; text: root.pageTitle(); color: "#f5b324"; font.pixelSize: 27; font.bold: true }
                        Text { objectName: "linkSummaryText"; text: root.linkSummary(); color: root.shcoreOk === 1 ? "#4ade80" : "#93a3b8"; font.pixelSize: 17 }
                    }
                    Button {
                        objectName: "fullScreen"
                        visible: !root.full && root.placeHeight > 0
                        width: 184; height: 50
                        label: "Full Screen"
                        base: "#1c2a3b"
                        onTapped: root.wantsFullScreen()
                    }
                }

                // Hero Card 1: Live 66 Hz SHCORE Powertrain (RPM + Crank Torque + Gear/Shaft)
                Rectangle {
                    width: col.width; height: 136; radius: 12; color: "#111b28"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 5
                        Row {
                            width: parent.width; spacing: 20
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "ENGINE SPEED (SHCORE 66 Hz)"; color: "#8ca0b8"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "rpmValueText"
                                    text: root.fmtRpm()
                                    color: root.rpm > 5400 ? "#ff4d2e" : "#ffffff"
                                    font.pixelSize: 35; font.bold: true
                                }
                                Text {
                                    objectName: "gearDriveText"
                                    text: root.fmtGearDrive() + "  |  Shaft: " + (root.isSet(root.shaftRaw) ? root.shaftRaw : "--")
                                    color: "#9fb0c4"; font.pixelSize: 17
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "CRANK TORQUE & SESSION PEAK"; color: "#34d0eb"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "torqueValueText"
                                    text: root.fmtTorque()
                                    color: root.torqueNm > 260 ? "#f5b324" : "#ffffff"
                                    font.pixelSize: 35; font.bold: true
                                }
                                Text {
                                    text: "Peak: " + root.peakTorqueNm + " Nm  |  Accel: " + root.fmtSignedG()
                                    color: "#9fb0c4"; font.pixelSize: 17
                                }
                            }
                        }
                        Rectangle {
                            width: parent.width; height: 12; radius: 5; color: "#080d14"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: root.clampW(root.isSet(root.rpm) ? (root.rpm / 6500.0) : 0.04, parent.width)
                                color: root.rpm > 5200 ? "#ff4d2e" : "#f5b324"
                            }
                        }
                    }
                }

                // Hero Card 2: Live QtVictoriaIF Speed, Heading, Range DTE & Fuel
                Rectangle {
                    width: col.width; height: 132; radius: 12; color: "#111b28"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 5
                        Row {
                            width: parent.width; spacing: 20
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "SPEED & HEADING (CARSTAT)"; color: "#38bdf8"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "speedValueText"
                                    text: root.fmtSpeed()
                                    color: "#ffffff"; font.pixelSize: 34; font.bold: true
                                }
                                Text {
                                    text: "Heading: " + root.fmtHeading() + "  |  Avg: " + (root.isSet(root.speedAvgKmh) ? (root.speedAvgKmh + " km/h") : "--")
                                    color: "#9fb0c4"; font.pixelSize: 17
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "RANGE TO EMPTY & FUEL"; color: "#f5b324"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "rangeValueText"
                                    text: root.fmtRange()
                                    color: "#ffffff"; font.pixelSize: 34; font.bold: true
                                }
                                Text {
                                    text: "FuelRaw: " + (root.isSet(root.fuelNowRaw) ? root.fuelNowRaw : "--") + "  |  Clim: " + (root.isSet(root.climateRaw) ? root.climateRaw : "--")
                                    color: "#9fb0c4"; font.pixelSize: 17
                                }
                            }
                        }
                        Rectangle {
                            width: parent.width; height: 11; radius: 5; color: "#080d14"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: root.clampW(root.isSet(root.rangeKm) ? (root.rangeKm / 700.0) : 0.04, parent.width)
                                color: "#38bdf8"
                            }
                        }
                    }
                }

                // Hero Card 3: Live Raw-0x8001 VCM DoIP UDS 0x22 (Coolant, Oil, Boost, HV SoC, 12V, DIM Odo)
                Rectangle {
                    width: col.width; height: 116; radius: 12; color: "#121f2c"
                    border.width: root.rawDoipState === 2 ? 2 : 0
                    border.color: "#4ade80"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 4
                        Row {
                            width: parent.width; spacing: 20
                            Column {
                                width: Math.floor(parent.width * 0.49)
                                Text { text: "COOLANT & OIL TEMP (UDS 0x22)"; color: "#4ade80"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "tempsValueText"
                                    text: root.fmtExtTemps()
                                    color: "#ffffff"; font.pixelSize: 28; font.bold: true
                                }
                                Text {
                                    objectName: "odo12vText"
                                    text: root.fmt12vAndOdo()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "BOOST & T8 HV BATTERY"; color: "#a78bfa"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "boostHvValueText"
                                    text: root.fmtHvAndBoost()
                                    color: "#ffffff"; font.pixelSize: 28; font.bold: true
                                }
                                Text {
                                    objectName: "doipStatusText"
                                    text: root.doipStatusLine()
                                    color: root.rawDoipState === 2 ? "#4ade80" : "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                        }
                    }
                }

                // Primary Action Row: Cycle DIM+IHU Page + Toggle Media Focus
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "pageBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 62
                        label: "Next Page (" + (root.page + 1) + "/4)"
                        base: "#f5b324"
                        textColor: "#0a1018"
                        onTapped: root.wantsPage()
                    }
                    Button {
                        objectName: "mediaBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 62
                        label: root.mediaOwned ? "DIM Media Focus: ACTIVE" : (root.mediaFocus ? "DIM Media Focus: ON" : "Media Focus: OFF (Radio)")
                        base: root.mediaOwned ? "#195c4b" : (root.mediaFocus ? "#1f4959" : "#222c38")
                        onTapped: root.wantsMedia()
                    }
                }

                // Secondary Row: Tear-Free Center Cluster Multi-Gauge (DTD1:) + Strict Live / Force Demo
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "hudBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        label: root.dimHudOverlay ? (root.dimHudActive ? "DIM Center HUD: LIVE" : "DIM Center HUD: WAIT") : "DIM Center HUD: OFF"
                        base: root.dimHudOverlay ? "#0f5c78" : "#1c2838"
                        onTapped: root.wantsHud()
                    }
                    Button {
                        objectName: "demoBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        label: root.demoMode ? "Source: Force Demo" : "Source: Strict Live"
                        base: root.demoMode ? "#6e4715" : "#1c2838"
                        onTapped: root.wantsDemo()
                    }
                }

                // Tertiary Row: Drop CSV Snapshot + 4 KB SHCORE Memory & Signal Dump to USB
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "markerBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        label: "Log Snapshot (#" + root.markerCnt + ")"
                        base: "#223246"
                        onTapped: root.wantsMarker()
                    }
                    Button {
                        objectName: "probeBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        enabled: root.probeState !== 1
                        label: root.probeLabel()
                        base: root.probeState === 2 ? "#1e6142" : "#2b3a4f"
                        onTapped: if (root.probeState !== 1) root.wantsProbe()
                    }
                }

                // Quaternary Full-Width Row: Multi-Packet Parked VCM Raw-0x8001 DoIP Check
                Button {
                    objectName: "vcmExpBtn"
                    width: col.width
                    height: 64
                    enabled: root.vcmExpState !== 1
                    label: root.vcmExpLabel()
                    base: root.vcmExpState === 2 ? "#156e40" : (root.vcmExpState === 3 ? "#3a2b58" : "#5c2b19")
                    onTapped: if (root.vcmExpState !== 1) root.wantsVcmExp()
                }

                Text {
                    width: col.width
                    color: "#7f90a4"
                    font.pixelSize: 16
                    wrapMode: Text.WordWrap
                    text: "Multi-Packet Raw-0x8001 DoIP: reads past VCM's 4ms 0x8002 ACK across ECM/TCM/BECM/DIM & SAs 0x0E80/0x0E81/0x0E00/0x1201 -> vcm_experiment.txt."
                }
            }
        }
    }
}
