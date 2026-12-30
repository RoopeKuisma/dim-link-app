// SPDX-License-Identifier: MIT
// DIM Link v0.2.3 — Zero-Dongle 66 Hz Power/Torque/RPM, T8 Mode, 0-100 Timer, 2-Axis G, GNSS Trip & APS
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
    property int apsOk: 0
    property int dimConnected: 0
    property int dimHudActive: 0
    property int probeState: 0
    property int probeSnapCnt: 0

    // 1. Live 66 Hz SHCORE Powertrain & Mechanical Power (-9999 = unset -> "--")
    property int rpm: -9999
    property int torqueNm: -9999
    property int peakTorqueNm: 0
    property int powerHp: -9999
    property int powerKwX10: -9999
    property int peakPowerHp: 0
    property int peakPowerKwX10: 0
    property int shaftRaw: -9999
    property int inDrive: 0
    property int t8Mode: 0

    // 2. Performance: Speed, Auto 0-100 Timer, 2-Axis G-Meter & GNSS Trip
    property int speedKmh: -9999
    property int topSpeedKmh: 0
    property int headingDeg10: -9999
    property int accelMg: 0
    property int latGMg: 0
    property int peakGMg: 0
    property int z100State: 0
    property int z100Ms: 0
    property int bestZ100Ms: 0
    property int tripDistM: 0
    property int gpsFixes: 0

    // 3. QtVictoriaIF + AppSettingLib (APS) Range, Fuel, Cabin & Tyres
    property int rangeKm: -9999
    property int rangeUnit: 0
    property int fuelNowRaw: -9999
    property int fuelAvgRaw: -9999
    property int speedAvgKmh: -9999
    property int tankLiters: -9999
    property int polestarLv: -9999
    property int powerMode: -9999
    property int climateRaw: -9999
    property int driverTempRaw: -9999
    property int openDoorsCnt: 0
    property int apsTyreKpa: -9999
    property int dayNight: 1
    property int illumLevel: 0
    property int dimSelCnt: 0
    property int markerCnt: 0

    signal wantsFullScreen()
    signal wantsPage()
    signal wantsMedia()
    signal wantsHud()
    signal wantsDemo()
    signal wantsMarker()
    signal wantsProbe()
    signal wantsReset()

    function isSet(v) {
        return v > -9000;
    }

    function fmt2Dec(whole, hund) {
        var h = Math.abs(hund) % 100;
        return whole + "." + (h < 10 ? "0" + h : h);
    }

    function pageTitle() {
        if (page === 0) return "1/4  POWERTRAIN: 66 Hz POWER, TORQUE & RPM";
        if (page === 1) return "2/4  PERFORMANCE: 0-100, 2-AXIS G & GNSS TRIP";
        if (page === 2) return "3/4  HYBRID & TRIP: T8 MODE, RANGE & FUEL";
        return "4/4  CABIN & CHASSIS: DOORS, TYRES & APS";
    }

    function fmtRpm() {
        return isSet(rpm) ? (rpm + " RPM") : "-- RPM";
    }

    function fmtPowerTorque() {
        if (!isSet(powerHp) && !isSet(torqueNm)) return "-- HP  \u2022  -- Nm";
        var hpStr = isSet(powerHp) ? (powerHp + " HP") : "-- HP";
        if (isSet(powerKwX10)) {
            var kwWhole = Math.floor(powerKwX10 / 10);
            var kwDec = Math.abs(powerKwX10 % 10);
            hpStr = hpStr + " (" + kwWhole + "." + kwDec + " kW)";
        }
        var tqStr = isSet(torqueNm) ? (torqueNm + " Nm") : "-- Nm";
        return hpStr + "  \u2022  " + tqStr;
    }

    function fmtPeakPower() {
        var kwWhole = Math.floor(peakPowerKwX10 / 10);
        var kwDec = Math.abs(peakPowerKwX10 % 10);
        return "Peak: " + peakPowerHp + " HP (" + kwWhole + "." + kwDec + " kW)  |  " + peakTorqueNm + " Nm";
    }

    function fmtT8Mode() {
        var m = "PARK / STANDBY";
        if (t8Mode === 1) m = "ICE IDLE / WARM";
        else if (t8Mode === 2) m = "PURE EV (ERAD)";
        else if (t8Mode === 3) m = "EV READY";
        else if (t8Mode === 4) m = "REGEN BRAKING";
        else if (t8Mode === 5) m = "TWIN-ENGINE AWD";
        var sh = isSet(shaftRaw) ? shaftRaw : "--";
        return "T8: " + m + "  |  Shaft: " + sh;
    }

    function t8ModeColor() {
        if (t8Mode === 2) return "#4ade80";
        if (t8Mode === 4) return "#38bdf8";
        if (t8Mode === 5) return "#f5b324";
        return "#9fb0c4";
    }

    function fmtSpeed() {
        return isSet(speedKmh) ? (speedKmh + " km/h") : "-- km/h";
    }

    function fmtHeading() {
        if (!isSet(headingDeg10)) return "--\u00b0";
        var deg = Math.round(headingDeg10 / 10);
        var dirs = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];
        var idx = Math.floor(((deg + 22) % 360) / 45);
        return deg + "\u00b0 " + dirs[idx];
    }

    function fmtSec(ms) {
        return fmt2Dec(Math.floor(ms / 1000), Math.floor((ms % 1000) / 10)) + " s";
    }

    function fmtZ100() {
        if (z100State === 2) return fmtSec(z100Ms) + " (RUN)";
        if (bestZ100Ms > 0) return fmtSec(bestZ100Ms) + " best";
        if (z100State === 1) return "ARMED (0 km/h)";
        return "STOP TO ARM";
    }

    function fmtSignedG(mg) {
        var s = mg >= 0 ? "+" : "-";
        var a = Math.abs(mg);
        return s + fmt2Dec(Math.floor(a / 1000), Math.floor((a % 1000) / 10)) + "G";
    }

    function fmtGMeter() {
        var pk = fmt2Dec(Math.floor(peakGMg / 1000), Math.floor((peakGMg % 1000) / 10)) + "G";
        return "Long " + fmtSignedG(accelMg) + "  |  Lat " + fmtSignedG(latGMg) + "  (Pk " + pk + ")";
    }

    function fmtRangeTrip() {
        var r = isSet(rangeKm) ? (rangeKm + (rangeUnit === 1 ? " mi" : " km")) : "-- km";
        var tr = fmt2Dec(Math.floor(tripDistM / 1000), Math.floor((tripDistM % 1000) / 10)) + " km";
        return r + "  \u2022  Trip " + tr;
    }

    function fmtFuelTank() {
        var avg = isSet(speedAvgKmh) ? (speedAvgKmh + " km/h") : "--";
        var fn = isSet(fuelNowRaw) ? fuelNowRaw : "--";
        var tk = isSet(tankLiters) ? (tankLiters + " L") : "-- L";
        return "Avg: " + avg + "  |  Fuel: " + fn + "  |  Tank: " + tk;
    }

    function fmtCabinDoors() {
        var d = openDoorsCnt === 0 ? "Doors SHUT" : (openDoorsCnt + " OPEN");
        return d + "  \u2022  Illum " + illumLevel + "/15";
    }

    function fmtClimateTyre() {
        var cl = isSet(climateRaw) ? (Math.floor(climateRaw / 10) + "." + Math.abs(climateRaw % 10) + "\u00b0C") : "--";
        var dt = isSet(driverTempRaw) ? (Math.floor(driverTempRaw / 10) + "." + Math.abs(driverTempRaw % 10) + "\u00b0C") : "--";
        var ty = isSet(apsTyreKpa) ? (apsTyreKpa + " kPa") : "ITPMS OK";
        return "Clim: " + cl + "  |  Set: " + dt + "  |  " + ty;
    }

    function linkSummary() {
        var s1 = shcoreOk === 1 ? "SHCORE:66Hz" : (demoMode ? "SHCORE:DEMO" : "SHCORE:WAIT");
        var s2 = (carstatOk & 4) ? ("GNSS:LIVE(" + gpsFixes + ")") : (carstatOk > 0 ? "CARSTAT:LIVE" : "CARSTAT:SIM");
        var s3 = apsOk ? "APS:LIVE" : "APS:WAIT";
        var s4 = mediaOwned ? "DIM:ACTIVE" : (dimConnected ? "DIM:BOUND" : "DIM:SIM");
        return s1 + " \u2022 " + s2 + " \u2022 " + s3 + " \u2022 " + s4;
    }

    function probeLabel() {
        if (probeState === 1) return "Dumping SHCORE+APS\u2026";
        if (probeState === 2) return "USB Saved (#" + probeSnapCnt + ")";
        if (probeState === 3) return "Saved Local (#" + probeSnapCnt + ")";
        return "Dump SHCORE+APS -> USB";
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
            Text { text: "DIM Link v0.2.3"; color: "#ffffff"; font.pixelSize: 38; font.bold: true }
            Text {
                text: (root.isSet(root.powerHp) ? (root.powerHp + " HP") : root.fmtRpm()) + "  \u2022  " + (root.isSet(root.torqueNm) ? (root.torqueNm + " Nm") : "-- Nm") + "  \u2022  " + root.fmtSpeed() + "  \u2022  DTE " + (root.isSet(root.rangeKm) ? (root.rangeKm + " km") : "--")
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
            contentHeight: col.height + 24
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
                        Text { objectName: "pageTitleText"; text: root.pageTitle(); color: "#f5b324"; font.pixelSize: 26; font.bold: true }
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

                // Hero Card 1: 66 Hz SHCORE Power (HP/kW), Crank Torque, RPM & T8 Propulsion Mode
                Rectangle {
                    width: col.width; height: 136; radius: 12; color: "#111b28"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 5
                        Row {
                            width: parent.width; spacing: 16
                            Column {
                                width: Math.floor(parent.width * 0.43)
                                Text { text: "ENGINE SPEED & T8 MODE (66 Hz)"; color: "#8ca0b8"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "rpmValueText"
                                    text: root.fmtRpm()
                                    color: root.rpm > 5400 ? "#ff4d2e" : "#ffffff"
                                    font.pixelSize: 34; font.bold: true
                                }
                                Text {
                                    objectName: "t8ModeText"
                                    text: root.fmtT8Mode()
                                    color: root.t8ModeColor(); font.pixelSize: 16; font.bold: true
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.54)
                                Text { text: "MECHANICAL POWER & CRANK TORQUE"; color: "#34d0eb"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "powerTorqueText"
                                    text: root.fmtPowerTorque()
                                    color: root.powerHp > 240 ? "#f5b324" : "#ffffff"
                                    font.pixelSize: 30; font.bold: true
                                }
                                Text {
                                    objectName: "peakPowerText"
                                    text: root.fmtPeakPower()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                        }
                        Rectangle {
                            width: parent.width; height: 12; radius: 5; color: "#080d14"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: root.clampW(root.isSet(root.powerHp) && root.powerHp > 0 ? (root.powerHp / 320.0) : (root.isSet(root.rpm) ? (root.rpm / 6500.0) : 0.04), parent.width)
                                color: root.rpm > 5200 ? "#ff4d2e" : "#f5b324"
                            }
                        }
                    }
                }

                // Hero Card 2: Performance — Speed, Auto-Armed 0-100 Stopwatch & 2-Axis G-Meter
                Rectangle {
                    width: col.width; height: 136; radius: 12; color: "#111b28"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 5
                        Row {
                            width: parent.width; spacing: 16
                            Column {
                                width: Math.floor(parent.width * 0.43)
                                Text { text: "SPEED & COMPASS (CARSTAT)"; color: "#38bdf8"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "speedValueText"
                                    text: root.fmtSpeed()
                                    color: "#ffffff"; font.pixelSize: 34; font.bold: true
                                }
                                Text {
                                    objectName: "topHeadingText"
                                    text: "Top: " + root.topSpeedKmh + " km/h  |  Hdg: " + root.fmtHeading()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.54)
                                Text { text: "AUTO 0-100 STOPWATCH & 2-AXIS G"; color: "#4ade80"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "z100ValueText"
                                    text: root.fmtZ100()
                                    color: root.z100State === 1 || root.bestZ100Ms > 0 ? "#4ade80" : "#ffffff"
                                    font.pixelSize: 31; font.bold: true
                                }
                                Text {
                                    objectName: "gMeterText"
                                    text: root.fmtGMeter()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                        }
                        Rectangle {
                            width: parent.width; height: 11; radius: 5; color: "#080d14"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: root.clampW(root.isSet(root.speedKmh) ? (root.speedKmh / 180.0) : 0.04, parent.width)
                                color: "#38bdf8"
                            }
                        }
                    }
                }

                // Hero Card 3: Range DTE, Precision GNSS Trip, APS Fuel Tank, Doors & Cabin
                Rectangle {
                    width: col.width; height: 126; radius: 12; color: "#121f2c"
                    Column {
                        x: 18; y: 8; width: parent.width - 36; spacing: 4
                        Row {
                            width: parent.width; spacing: 16
                            Column {
                                width: Math.floor(parent.width * 0.48)
                                Text { text: "RANGE DTE & GNSS TRIP"; color: "#f5b324"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "rangeTripText"
                                    text: root.fmtRangeTrip()
                                    color: "#ffffff"; font.pixelSize: 28; font.bold: true
                                }
                                Text {
                                    objectName: "fuelTankText"
                                    text: root.fmtFuelTank()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                            Column {
                                width: Math.floor(parent.width * 0.49)
                                Text { text: "CABIN, DOORS & APS CHASSIS"; color: "#a78bfa"; font.pixelSize: 17; font.bold: true }
                                Text {
                                    objectName: "cabinDoorsText"
                                    text: root.fmtCabinDoors()
                                    color: root.openDoorsCnt > 0 ? "#ff4d2e" : "#ffffff"
                                    font.pixelSize: 28; font.bold: true
                                }
                                Text {
                                    objectName: "climateTyreText"
                                    text: root.fmtClimateTyre()
                                    color: "#9fb0c4"; font.pixelSize: 16
                                }
                            }
                        }
                        Rectangle {
                            width: parent.width; height: 10; radius: 5; color: "#080d14"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: root.clampW(root.isSet(root.rangeKm) ? (root.rangeKm / 700.0) : 0.04, parent.width)
                                color: "#a78bfa"
                            }
                        }
                    }
                }

                // Row 1: Cycle DIM+IHU Page + Toggle Media Focus
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "pageBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        label: "Next Page (" + (root.page + 1) + "/4)"
                        base: "#f5b324"
                        textColor: "#0a1018"
                        onTapped: root.wantsPage()
                    }
                    Button {
                        objectName: "mediaBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 60
                        label: root.mediaOwned ? "DIM Media Focus: ACTIVE" : (root.mediaFocus ? "DIM Media Focus: ON" : "Media Focus: OFF (Radio)")
                        base: root.mediaOwned ? "#195c4b" : (root.mediaFocus ? "#1f4959" : "#222c38")
                        onTapped: root.wantsMedia()
                    }
                }

                // Row 2: Tear-Free 12.3" DIM Center HUD + Reset Peaks, Trip & 0-100
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "hudBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 58
                        label: root.dimHudOverlay ? (root.dimHudActive ? "DIM Center HUD: LIVE" : "DIM Center HUD: WAIT") : "DIM Center HUD: OFF"
                        base: root.dimHudOverlay ? "#0f5c78" : "#1c2838"
                        onTapped: root.wantsHud()
                    }
                    Button {
                        objectName: "resetBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 58
                        label: "Reset Peaks, Trip & 0-100"
                        base: "#312952"
                        onTapped: root.wantsReset()
                    }
                }

                // Row 3: Log CSV Snapshot + Dump 4 KB SHCORE + APS to USB
                Row {
                    width: col.width; spacing: 12
                    Button {
                        objectName: "markerBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 58
                        label: "Log Snapshot (#" + root.markerCnt + ")"
                        base: "#223246"
                        onTapped: root.wantsMarker()
                    }
                    Button {
                        objectName: "probeBtn"
                        width: Math.floor((col.width - 12) * 0.5)
                        height: 58
                        enabled: root.probeState !== 1
                        label: root.probeLabel()
                        base: root.probeState === 2 ? "#1e6142" : "#2b3a4f"
                        onTapped: if (root.probeState !== 1) root.wantsProbe()
                    }
                }

                // Row 4: Full-Width Strict Live vs Force Demo Toggle
                Button {
                    objectName: "demoBtn"
                    width: col.width
                    height: 56
                    label: root.demoMode ? "Source: Force Demo (Tap for Strict Live)" : "Source: Strict Live (Zero-Dongle 66 Hz SHCORE + GNSS + APS)"
                    base: root.demoMode ? "#6e4715" : "#182636"
                    onTapped: root.wantsDemo()
                }

                Text {
                    width: col.width
                    color: "#7f90a4"
                    font.pixelSize: 15
                    wrapMode: Text.WordWrap
                    text: "100% internal IHU 3.2: 66 Hz SHCORE Power/Torque/RPM, T8 Mode, Auto 0-100, 2-Axis G, GNSS Trip & APS."
                }
            }
        }
    }
}
