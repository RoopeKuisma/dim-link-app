#!/usr/bin/env python3
"""Desktop Qt / PySide6 QML verification for dim-link-app/build/pkg (v0.2.3)."""
import sys
from pathlib import Path
from PySide6.QtCore import QObject, QUrl
from PySide6.QtGui import QColor, QGuiApplication
from PySide6.QtQuick import QQuickView

pkg = Path(sys.argv[1])
ev = {k: 0 for k in ("full", "page", "media", "hud", "demo", "marker", "probe", "reset")}
bad = []

app = QGuiApplication([])
view = QQuickView()
view.setResizeMode(QQuickView.SizeRootObjectToView)
view.resize(768, 1024)
view.setColor(QColor("#0a1018"))
view.setSource(QUrl.fromLocalFile(str((pkg / "qml/main.qml").resolve())))
root = view.rootObject()
if not root:
    print("FAIL  main.qml failed to load")
    sys.exit(1)

root.wantsFullScreen.connect(lambda: ev.__setitem__("full", ev["full"] + 1))
root.wantsPage.connect(lambda: ev.__setitem__("page", ev["page"] + 1))
root.wantsMedia.connect(lambda: ev.__setitem__("media", ev["media"] + 1))
root.wantsHud.connect(lambda: ev.__setitem__("hud", ev["hud"] + 1))
root.wantsDemo.connect(lambda: ev.__setitem__("demo", ev["demo"] + 1))
root.wantsMarker.connect(lambda: ev.__setitem__("marker", ev["marker"] + 1))
root.wantsProbe.connect(lambda: ev.__setitem__("probe", ev["probe"] + 1))
root.wantsReset.connect(lambda: ev.__setitem__("reset", ev["reset"] + 1))


def tap(name):
    b = root.findChild(QObject, name)
    if not b:
        bad.append(f"missing button {name!r}")
        return
    b.tapped.emit()
    app.processEvents()


def expect(what, got, want):
    if got != want:
        bad.append(f"{what}: got {got!r}, want {want!r}")


# 1. Strict-Live Unset Rendering (-- instead of fake demo values!)
expect("unset rpm text", root.findChild(QObject, "rpmValueText").property("text"), "-- RPM")
expect("unset power/torque text", root.findChild(QObject, "powerTorqueText").property("text"), "-- HP  \u2022  -- Nm")
expect("unset speed text", root.findChild(QObject, "speedValueText").property("text"), "-- km/h")
expect("unset z100 text", root.findChild(QObject, "z100ValueText").property("text"), "STOP TO ARM")
expect("unset range/trip text", root.findChild(QObject, "rangeTripText").property("text"), "-- km  \u2022  Trip 0.00 km")

# 2. Populate live zero-dongle SHCORE + CarStat + GNSS + APS telemetry
for k, v in (
    ("rpm", 3000), ("torqueNm", 240), ("powerHp", 103), ("powerKwX10", 754),
    ("peakPowerHp", 245), ("peakPowerKwX10", 1827), ("peakTorqueNm", 360),
    ("shaftRaw", 1820), ("inDrive", 1), ("t8Mode", 5),
    ("speedKmh", 105), ("topSpeedKmh", 118), ("headingDeg10", 1830),
    ("accelMg", 280), ("latGMg", -340), ("peakGMg", 440),
    ("z100State", 3), ("z100Ms", 5420), ("bestZ100Ms", 5420),
    ("tripDistM", 14280), ("gpsFixes", 19),
    ("rangeKm", 510), ("speedAvgKmh", 57), ("fuelNowRaw", 74), ("tankLiters", 70),
    ("climateRaw", 215), ("driverTempRaw", 210), ("openDoorsCnt", 0),
    ("apsTyreKpa", 250), ("illumLevel", 12),
    ("shcoreOk", 1), ("carstatOk", 7), ("apsOk", 1), ("mediaOwned", 1),
):
    root.setProperty(k, v)
app.processEvents()

expect("live rpm text", root.findChild(QObject, "rpmValueText").property("text"), "3000 RPM")
expect("live t8 mode text", root.findChild(QObject, "t8ModeText").property("text"), "T8: TWIN-ENGINE AWD  |  Shaft: 1820")
expect("live power/torque text", root.findChild(QObject, "powerTorqueText").property("text"), "103 HP (75.4 kW)  \u2022  240 Nm")
expect("live peak power text", root.findChild(QObject, "peakPowerText").property("text"), "Peak: 245 HP (182.7 kW)  |  360 Nm")
expect("live speed text", root.findChild(QObject, "speedValueText").property("text"), "105 km/h")
expect("live z100 text", root.findChild(QObject, "z100ValueText").property("text"), "5.42 s best")
expect("live gmeter text", root.findChild(QObject, "gMeterText").property("text"), "Long +0.28G  |  Lat -0.34G  (Pk 0.44G)")
expect("live range/trip text", root.findChild(QObject, "rangeTripText").property("text"), "510 km  \u2022  Trip 14.28 km")
expect("live fuel/tank text", root.findChild(QObject, "fuelTankText").property("text"), "Avg: 57 km/h  |  Fuel: 74  |  Tank: 70 L")
expect("live cabin/doors text", root.findChild(QObject, "cabinDoorsText").property("text"), "Doors SHUT  \u2022  Illum 12/15")
expect("live climate/tyre text", root.findChild(QObject, "climateTyreText").property("text"), "Clim: 21.5\u00b0C  |  Set: 21.0\u00b0C  |  250 kPa")
expect("live link summary", root.findChild(QObject, "linkSummaryText").property("text"), "SHCORE:66Hz \u2022 GNSS:LIVE(19) \u2022 APS:LIVE \u2022 DIM:ACTIVE")

# 3. Tile & Fullscreen placement
for k, v in (("placeX", 8), ("placeY", 499), ("placeWidth", 748), ("placeHeight", 397), ("full", 0), ("banner", 179)):
    root.setProperty(k, v)
view.show()
app.processEvents()

fs = root.findChild(QObject, "fullScreen")
expect("tile fullscreen visible", fs.property("visible"), True)
tap("fullScreen")
expect("wantsFullScreen emitted", ev["full"], 1)

for k, v in (("placeX", 10), ("placeY", 56), ("placeWidth", 748), ("placeHeight", 856), ("full", 1), ("banner", 0)):
    root.setProperty(k, v)
app.processEvents()
expect("full fullscreen hidden", fs.property("visible"), False)

# 4. Test all 7 action buttons (including Reset Peaks, Trip & 0-100)
for bname, sig in (
    ("pageBtn", "page"),
    ("mediaBtn", "media"),
    ("hudBtn", "hud"),
    ("resetBtn", "reset"),
    ("markerBtn", "marker"),
    ("probeBtn", "probe"),
    ("demoBtn", "demo"),
):
    tap(bname)
    expect(f"{sig} signal", ev[sig], 1)

pbtn = root.findChild(QObject, "probeBtn")
root.setProperty("probeState", 1)
app.processEvents()
expect("probe busy disabled", pbtn.property("enabled"), False)
tap("probeBtn")
expect("probe not re-emitted while busy", ev["probe"], 1)

root.setProperty("probeState", 2)
root.setProperty("probeSnapCnt", 3)
app.processEvents()
expect("probe saved label", pbtn.property("label"), "USB Saved (#3)")

print("PASS  qml" if not bad else "FAIL  qml", *bad, sep="  ")
sys.exit(1 if bad else 0)
