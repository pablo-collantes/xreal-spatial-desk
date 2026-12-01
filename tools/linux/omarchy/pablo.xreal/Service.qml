import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons

// State for the XREAL panel (One or 1S).
//
// Everything that talks to the glasses lives in glasses.py, a thin layer over
// tools/linux/xreal.py that opens one short control connection per call and
// prints one JSON line. Keeping the protocol there means one implementation
// for the CLI, the desk and this panel.
//
// The glasses are read only while the panel is open (`active`), at most every
// refreshIntervalSec, and never while an action is in flight: something else
// is usually streaming the IMU from the same glasses, and a closed panel has no
// business on their control port.
Item {
  id: root

  property var settings: ({})
  property bool active: false

  readonly property string helperPath: decodeURIComponent(String(Qt.resolvedUrl("glasses.py")).replace(/^file:\/\//, ""))
  readonly property int refreshIntervalSec: intSetting("refreshIntervalSec", 2, 2, 60)

  // The last state read (xreal.state_dict), null until the first answer.
  property var glasses: null
  // The Hyprland output showing the glasses (glasses.py display_info).
  property var display: ({ present: false })
  property bool reachable: false
  property bool known: false
  property string firmware: ""
  property string lastError: ""
  property string actionStatus: ""
  property string pendingAction: ""
  property string pendingShape: ""

  // Values the user just chose, shown until the glasses answer with theirs, so
  // a slider doesn't jump back to the old value while the set is in flight.
  property var optimistic: ({})

  // Bumped by every action, so a status poll that started before it can't
  // land afterwards with the old values.
  property int actionSerial: 0
  property int statusSerial: 0

  readonly property bool busy: actionProcess.running
  readonly property bool switchingShape: busy && pendingAction === "shape"
  readonly property bool hasState: glasses !== null && glasses !== undefined

  // No getter on the glasses for these two: the last value sent, or -1.
  readonly property int brightness: shown("brightness", hasState && glasses.brightness !== null && glasses.brightness !== undefined ? glasses.brightness : -1)
  readonly property int dimmer: shown("dimmer", hasState && glasses.dimmer !== null && glasses.dimmer !== undefined ? glasses.dimmer : -1)
  readonly property int mode: shown("mode", hasState ? glasses.mode : -1)
  readonly property string shape: switchingShape ? pendingShape : (hasState ? glasses.shape : "")
  readonly property bool stabilizer: shown("stabilizer", hasState ? glasses.stabilizer : false)
  readonly property real diagonal: shown("diagonal", hasState ? glasses.diagonal : 0)
  readonly property real distance: shown("distance", hasState ? glasses.distance : 0)
  readonly property bool sizeKnown: hasState && glasses.inchesPerSize > 0 && glasses.diagonalMax > glasses.diagonalMin
  readonly property bool displayMismatch: hasState && display && display.present === true
                                          && display.matches === false && !switchingShape

  readonly property var modeNames: ["Anchor", "Follow", "Side View", "UltraWide"]
  readonly property var tintNames: ["Clear", "Medium", "Dark"]
  // The plugged-in model's shapes (xreal.Model.shapes): the One's until the glasses answer.
  readonly property var shapeNames: hasState && glasses.shapes ? glasses.shapes : ["16:9", "21:9", "32:9"]
  readonly property string modelName: hasState && glasses.model ? glasses.model : "XREAL One"

  function setting(name, fallback) {
    var value = settings ? settings[name] : undefined
    return value === undefined || value === null ? fallback : value
  }

  function intSetting(name, fallback, min, max) {
    var n = parseInt(String(setting(name, fallback)), 10)
    if (!isFinite(n)) n = fallback
    return Math.max(min, Math.min(max, n))
  }

  function shown(name, fallback) {
    return optimistic[name] !== undefined ? optimistic[name] : fallback
  }

  function setOptimistic(name, value) {
    var next = ({})
    for (var k in optimistic) next[k] = optimistic[k]
    next[name] = value
    optimistic = next
  }

  // The horizontal angle the screen fills: half-width from the diagonal and
  // the shape's pixel aspect, then 2·atan(half-width / distance).
  function degreesFor(diagonal, width, distance, height) {
    if (!(diagonal > 0 && width > 0 && distance > 0)) return 0
    var h = height > 0 ? height : 1080
    var half = diagonal * 0.0254 * width / Math.sqrt(width * width + h * h) / 2
    return 2 * Math.atan(half / distance) * 180 / Math.PI
  }

  function inchesPerMetre() {
    return hasState && glasses.distance > 0 ? glasses.diagonal / glasses.distance : 0
  }

  function summary() {
    if (switchingShape) return "Switching to " + pendingShape + "…"
    if (!known) return "Reading the glasses…"
    if (!reachable || !hasState) return "Not connected"
    var deg = degreesFor(diagonal, glasses.width, distance, glasses.height)
    return glasses.shape + " · " + (modeNames[mode] || "mode " + mode) + " · "
         + Math.round(diagonal) + "\" · " + Math.round(deg) + "°"
  }

  function refresh(full) {
    if (statusProcess.running || actionProcess.running) return
    statusSerial = actionSerial
    statusProcess.command = ["python3", helperPath, "status"].concat(full || firmware === "" ? ["--full"] : [])
    statusProcess.running = true
  }

  function run(kind, args, label) {
    if (actionProcess.running) return false
    pendingAction = kind
    actionStatus = label
    actionSerial += 1
    actionProcess.command = ["python3", helperPath].concat(args)
    actionProcess.running = true
    return true
  }

  function setBrightness(level) {
    level = Math.max(0, Math.min(9, Math.round(level)))
    if (run("set", ["set", "brightness", String(level)], "Brightness " + level + "…")) setOptimistic("brightness", level)
  }

  function setDimmer(tint) {
    if (tint < 0 || tint > 2) return
    if (run("set", ["set", "dimmer", String(tint)], "Lens tint: " + tintNames[tint].toLowerCase() + "…")) setOptimistic("dimmer", tint)
  }

  function setMode(value) {
    if (!hasState || value < 0 || value > 3) return
    if (run("set", ["set", "mode", String(value)], modeNames[value] + " mode…")) setOptimistic("mode", value)
  }

  function setStabilizer(on) {
    if (!hasState) return
    if (run("set", ["set", "stabilizer", on ? "1" : "0"], "Stabilizer " + (on ? "on" : "off") + "…")) setOptimistic("stabilizer", on)
  }

  // The slider works in inches, as the glasses' own menu does; the glasses
  // take a factor, the diagonal over the inches one unit of it makes.
  function setDiagonal(inches) {
    if (!sizeKnown) return
    var factor = inches / glasses.inchesPerSize
    factor = Math.max(glasses.sizeMin, Math.min(glasses.sizeMax, factor))
    if (run("set", ["set", "size", factor.toFixed(4)], "Size " + Math.round(inches) + "\"…")) setOptimistic("diagonal", inches)
  }

  function setDistance(metres) {
    if (!hasState) return
    metres = Math.max(1, Math.min(10, Math.round(metres * 10) / 10))
    if (run("set", ["set", "distance", metres.toFixed(1)], "Distance " + metres.toFixed(1) + " m…")) {
      setOptimistic("distance", metres)
      // The factor stays, so the diagonal follows the distance.
      setOptimistic("diagonal", inchesPerMetre() * metres)
    }
  }

  function setShape(label) {
    if (!hasState || label === glasses.shape) return
    if (run("shape", ["shape", label], "Switching to " + label + ": the display re-plugs, about 2 s…")) pendingShape = label
  }

  function recenter() {
    return run("recenter", ["recenter"], "Recentering…")
  }

  function fixDisplay() {
    run("display", ["display"], "Setting the display mode…")
  }

  function elide(text) {
    var value = String(text || "").replace(/\s+/g, " ").replace(/^\s+|\s+$/g, "")
    return value.length > 140 ? value.substring(0, 137) + "…" : value
  }

  function parse(raw) {
    var lines = String(raw || "").trim().split("\n")
    try { return JSON.parse(lines[lines.length - 1]) } catch (e) { return null }
  }

  function take(data) {
    known = true
    if (data.display) display = data.display
    if (data.glasses) {
      glasses = data.glasses
      reachable = true
      if (data.glasses.firmware) firmware = String(data.glasses.firmware)
    }
  }

  Timer {
    id: pollTimer
    interval: root.refreshIntervalSec * 1000
    repeat: true
    running: root.active
    triggeredOnStart: true
    onTriggered: root.refresh(false)
  }

  Timer {
    id: actionStatusTimer
    interval: 3200
    onTriggered: root.actionStatus = ""
  }

  Process {
    id: statusProcess
    running: false
    command: []
    stdout: StdioCollector { id: statusOut; waitForEnd: true }
    stderr: StdioCollector { id: statusErr; waitForEnd: true }
    onExited: function(exitCode) {
      // An action started meanwhile: its answer is the newer one.
      if (root.statusSerial !== root.actionSerial || actionProcess.running) return
      var data = root.parse(statusOut.text)
      if (!data) {
        root.known = true
        root.lastError = root.elide(statusErr.text || "glasses.py gave no answer")
        return
      }
      if (data.ok) {
        root.take(data)
        root.lastError = ""
      } else {
        root.known = true
        root.reachable = false
        if (data.display) root.display = data.display
        root.lastError = root.elide(data.error)
      }
    }
  }

  Process {
    id: actionProcess
    running: false
    command: []
    stdout: StdioCollector { id: actionOut; waitForEnd: true }
    stderr: StdioCollector { id: actionErr; waitForEnd: true }
    onExited: function(exitCode) {
      var data = root.parse(actionOut.text)
      root.optimistic = ({})
      if (data && data.glasses) root.take(data)
      else if (data && data.display) root.display = data.display
      if (!data) {
        root.lastError = root.elide(actionErr.text || "glasses.py gave no answer")
        root.actionStatus = root.lastError
      } else if (!data.ok) {
        root.lastError = root.elide(data.error)
        root.actionStatus = root.lastError
      } else {
        root.lastError = ""
        root.actionStatus = data.note ? root.elide(data.note) : "Done"
      }
      root.pendingAction = ""
      root.pendingShape = ""
      actionStatusTimer.restart()
      // A failed action may mean the glasses went away; ask again.
      if (!data || !data.ok) Qt.callLater(function() { root.refresh(false) })
    }
  }
}
