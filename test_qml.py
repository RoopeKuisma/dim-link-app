#!/usr/bin/env python3
"""Desktop Qt / PySide6 QML verification for dim-link-app/build/pkg (v0.2.2)."""
import sys
from pathlib import Path
from PySide6.QtCore import QObject, QUrl
from PySide6.QtGui import QColor, QGuiApplication
from PySide6.QtQuick import QQuickView

pkg = Path(sys.argv[1])
ev = {k: 0 for k in ("full", "page", "media", "hud", "demo", "marker", "probe", "vcm")}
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
root.wantsVcmExp.connect(lambda: ev.__setitem__("vcm", ev["vcm"] + 1))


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


# Strict-Live Unset Rendering (-- instead of fake demo values!)
expect("unset rpm text", root.findChild(QObject, "rpmValueText").property("text"), "-- RPM")
expect("unset torque text", root.findChild(QObject, "torqueValueText").property("text"), "-- Nm")
expect("unset speed text", root.findChild(QObject, "speedValueText").property("text"), "-- km/h")
expect("unset range text", root.findChild(QObject, "rangeValueText").property("text"), "-- km")
expect("unset temps text", root.findChild(QObject, "tempsValueText").property("text"), "Clt --  \u2022  Oil --")
expect("unset boost/hv text", root.findChild(QObject, "boostHvValueText").property("text"), "-- bar  \u2022  HV --%")

# Populate live SHCORE + CarStat + Raw-0x8001 DoIP telemetry
for k, v in (
    ("rpm", 2350), ("torqueNm", 196), ("speedKmh", 84), ("rangeKm", 510),
    ("coolantC", 88), ("oilTempC", 96), ("boostBarX100", 85), ("hvSocX10", 784),
    ("gear", 3), ("dimOdoKm", 148230), ("batt12vMv", 14250),
    ("rawDoipState", 2), ("rawDoipRxCnt", 14),
):
    root.setProperty(k, v)
app.processEvents()

expect("live rpm text", root.findChild(QObject, "rpmValueText").property("text"), "2350 RPM")
expect("live torque text", root.findChild(QObject, "torqueValueText").property("text"), "196 Nm")
expect("live speed text", root.findChild(QObject, "speedValueText").property("text"), "84 km/h")
expect("live range text", root.findChild(QObject, "rangeValueText").property("text"), "510 km")
expect("live temps text", root.findChild(QObject, "tempsValueText").property("text"), "Clt 88\u00b0C  \u2022  Oil 96\u00b0C")
expect("live boost/hv text", root.findChild(QObject, "boostHvValueText").property("text"), "+0.85 bar  \u2022  HV 78%")
expect("live odo/12v text", root.findChild(QObject, "odo12vText").property("text"), "12V: 14.3V  |  DIM Odo: 148230 km")
expect("live doip status", root.findChild(QObject, "doipStatusText").property("text"), "VCM 0x8001: LIVE (14 pkts)")
expect("live gear text", "Gear: D3" in root.findChild(QObject, "gearDriveText").property("text"), True)

# Tile & Fullscreen placement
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

# Test all action buttons + VCM Multi-Packet DoIP button
tap("pageBtn")
expect("page signal", ev["page"], 1)
tap("mediaBtn")
expect("media signal", ev["media"], 1)
tap("hudBtn")
expect("hud signal", ev["hud"], 1)
tap("demoBtn")
expect("demo signal", ev["demo"], 1)
tap("markerBtn")
expect("marker signal", ev["marker"], 1)
tap("probeBtn")
expect("probe signal", ev["probe"], 1)

vbtn = root.findChild(QObject, "vcmExpBtn")
expect("vcm idle label", vbtn.property("label"), "Run Parked VCM Multi-Packet DoIP Check -> USB")
tap("vcmExpBtn")
expect("vcm signal", ev["vcm"], 1)

root.setProperty("vcmExpState", 1)
app.processEvents()
expect("vcm busy disabled", vbtn.property("enabled"), False)
tap("vcmExpBtn")
expect("vcm not re-emitted while busy", ev["vcm"], 1)

root.setProperty("vcmExpState", 2)
app.processEvents()
expect("vcm live 0x62 label", vbtn.property("label"), "VCM Breakthrough: UDS 0x62 LIVE! (Saved USB)")

root.setProperty("vcmExpState", 3)
app.processEvents()
expect("vcm trace saved label", vbtn.property("label"), "VCM Trace Saved -> vcm_experiment.txt")

print("PASS  qml" if not bad else "FAIL  qml", *bad, sep="  ")
sys.exit(1 if bad else 0)
