import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Ui

// The XREAL One's or 1S's controls in the bar, so the buttons on the side of the
// glasses can stay untouched: brightness, lens tint, screen mode and shape,
// size, distance, stabilizer and recenter.
//
// The panel reads the glasses only while it is open. A shape switch re-plugs
// the glasses' display, so glasses.py waits for the new mode and sets it in
// Hyprland; the panel says so while it waits.
Panel {
  id: root
  moduleName: "pablo.xreal"
  ipcTarget: "pablo.xreal"
  manageIpc: false

  // Cursor rows, top to bottom. DISPLAY only exists while Hyprland shows the
  // glasses in a mode their shape doesn't give.
  readonly property int rowBrightness: 0
  readonly property int rowTint: 1
  readonly property int rowMode: 2
  readonly property int rowShape: 3
  readonly property int rowSize: 4
  readonly property int rowDistance: 5
  readonly property int rowStabilizer: 6
  readonly property int rowRecenter: 7
  readonly property int rowDisplay: 8
  readonly property int rowCount: 9

  property int rowIndex: 0
  property bool cursorActive: false
  // Which chip the keyboard is on in a chips row.
  property int chipIndex: 0

  // A value the arrow keys are walking a slider to; sent once they stop.
  property int nudgeRow: -1
  property real nudgeValue: 0

  readonly property color foreground: bar ? bar.foreground : Color.foreground
  readonly property color urgent: bar ? bar.urgent : Color.urgent
  readonly property color dim: Qt.darker(foreground, 1.55)
  readonly property string fontFamily: bar ? bar.fontFamily : Style.font.family

  // Nerd Font glyphs by codepoint: the private-use points above U+FFFF don't
  // survive every editor round-trip as literals.
  readonly property string glyphGlasses: String.fromCodePoint(0xF02AA)   // md-glasses
  readonly property string glyphRecenter: String.fromCodePoint(0xF0349)  // md-crosshairs-gps
  readonly property string glyphRefresh: String.fromCodePoint(0xF0450)   // md-refresh
  readonly property string glyphMonitor: String.fromCodePoint(0xF0379)   // md-monitor

  readonly property bool live: xreal.reachable && xreal.hasState

  function rowEnabled(row) {
    if (row === rowBrightness || row === rowTint || row === rowRecenter) return true
    if (row === rowDisplay) return xreal.displayMismatch
    if (row === rowSize) return live && xreal.sizeKnown
    return live
  }

  function chipCount(row) {
    if (row === rowTint) return 3
    if (row === rowMode) return 4
    if (row === rowShape) return 3
    return 0
  }

  function chipSelected(row) {
    if (row === rowTint) return xreal.dimmer
    if (row === rowMode) return xreal.mode
    if (row === rowShape) return xreal.shapeNames.indexOf(xreal.shape)
    return -1
  }

  function setCursor(row) {
    cursorActive = true
    if (rowIndex === row) return
    rowIndex = row
    chipIndex = Math.max(0, chipSelected(row))
  }

  function moveCursor(dx, dy) {
    cursorActive = true
    if (dy !== 0) {
      var next = rowIndex
      for (var i = 0; i < rowCount; i++) {
        next = Math.max(0, Math.min(rowCount - 1, next + dy))
        if (rowEnabled(next)) break
      }
      if (rowEnabled(next)) setCursor(next)
      return
    }
    if (chipCount(rowIndex) > 0) {
      chipIndex = Math.max(0, Math.min(chipCount(rowIndex) - 1, chipIndex + dx))
    } else if (rowIndex === rowBrightness) {
      nudge(rowBrightness, sliderValue(rowBrightness) + dx, 0, 9)
    } else if (rowIndex === rowSize && xreal.sizeKnown) {
      var step = Math.max(1, Math.round((xreal.glasses.diagonalMax - xreal.glasses.diagonalMin) / 25))
      nudge(rowSize, sliderValue(rowSize) + dx * step, xreal.glasses.diagonalMin, xreal.glasses.diagonalMax)
    } else if (rowIndex === rowDistance && live) {
      nudge(rowDistance, sliderValue(rowDistance) + dx * 0.5, 1, 10)
    }
  }

  function activateCursor() {
    if (!rowEnabled(rowIndex)) return
    if (rowIndex === rowTint) xreal.setDimmer(chipIndex)
    else if (rowIndex === rowMode) xreal.setMode(chipIndex)
    else if (rowIndex === rowShape) xreal.setShape(xreal.shapeNames[chipIndex])
    else if (rowIndex === rowStabilizer) xreal.setStabilizer(!xreal.stabilizer)
    else if (rowIndex === rowRecenter) xreal.recenter()
    else if (rowIndex === rowDisplay) xreal.fixDisplay()
    else if (nudgeRow === rowIndex) { nudgeTimer.stop(); sendNudge() }
  }

  function sliderValue(row) {
    if (nudgeRow === row) return nudgeValue
    if (row === rowBrightness) return xreal.brightness >= 0 ? xreal.brightness : 5
    if (row === rowSize) return xreal.diagonal
    return xreal.distance
  }

  function nudge(row, value, min, max) {
    nudgeRow = row
    nudgeValue = Math.max(min, Math.min(max, value))
    nudgeTimer.restart()
  }

  function sendNudge() {
    if (nudgeRow < 0) return
    if (xreal.busy) { nudgeTimer.restart(); return }
    var row = nudgeRow
    var value = nudgeValue
    nudgeRow = -1
    if (row === rowBrightness) xreal.setBrightness(value)
    else if (row === rowSize) xreal.setDiagonal(value)
    else if (row === rowDistance) xreal.setDistance(value)
  }

  function sizeText(inches, distance) {
    if (!xreal.hasState) return ""
    return Math.round(inches) + "\" · " + Math.round(xreal.degreesFor(inches, xreal.glasses.width, distance, xreal.glasses.height)) + "°"
  }

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  onOpenedChanged: if (opened) {
    cursorActive = false
    rowIndex = 0
    nudgeRow = -1
    Qt.callLater(function() { keyCatcher.forceActiveFocus() })
  }

  Service {
    id: xreal
    settings: root.settings
    active: root.opened
  }

  Timer {
    id: nudgeTimer
    interval: 450
    onTriggered: root.sendNudge()
  }

  ShellIpc {
    target: root.ipcTarget
    function open(): void { root.open() }
    function close(): void { root.close() }
    function show(): void { root.open() }
    function hide(): void { root.close() }
    function toggle(): void { root.toggle() }
    function recenter(): string { return xreal.recenter() ? "ok" : "busy" }
    function status(): string { return xreal.summary() }
    // What the last action said, while the panel still shows it (about 3 s).
    function message(): string { return xreal.busy ? "busy: " + xreal.actionStatus : xreal.actionStatus }
  }

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    iconComponent: Component {
      Item {
        Text {
          anchors.centerIn: parent
          textFormat: Text.PlainText
          text: root.glyphGlasses
          color: root.barForeground
          font.family: root.fontFamily
          font.pixelSize: Style.font.icon
          opacity: xreal.busy ? 0.6 : 1.0
          Behavior on opacity { NumberAnimation { duration: Style.duration(160) } }
        }
      }
    }
    // Right-click recenters without opening anything: the one thing worth
    // doing blind, with the glasses on.
    onPressed: function(buttonCode) {
      if (buttonCode === Qt.RightButton) xreal.recenter()
      else root.toggle()
    }
  }

  KeyboardPanel {
    id: panel
    anchorItem: button
    owner: root
    bar: root.bar
    open: root.opened
    focusTarget: keyCatcher
    contentWidth: panel.fittedContentWidth(Style.space(400))
    contentHeight: panel.fittedContentHeight(column.implicitHeight, Style.space(860))

    PanelKeyCatcher {
      id: keyCatcher
      anchors.fill: parent
      onMoveRequested: function(dx, dy) {
        if (!root.cursorActive) { root.setCursor(root.rowIndex); return }
        root.moveCursor(dx, dy)
      }
      onActivateRequested: if (root.cursorActive) root.activateCursor()
      onCloseRequested: root.close()
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onTextKey: function(t) {
        if (t >= "0" && t <= "9") xreal.setBrightness(parseInt(t, 10))
        else if (t === "c" || t === "C") xreal.recenter()
        else if (t === "r" || t === "R") xreal.refresh(true)
      }

      Flickable {
        id: scroller
        anchors.fill: parent
        clip: true
        contentWidth: width
        contentHeight: column.implicitHeight
        interactive: contentHeight > height
        boundsBehavior: Flickable.StopAtBounds

        Column {
          id: column
          width: scroller.width
          spacing: Style.space(12)

          PanelHero {
            width: parent.width
            title: xreal.modelName
            meta: xreal.summary()
            // 2.1.0.20261111160643: the version without its build stamp.
            detail: xreal.firmware !== "" ? "fw " + xreal.firmware.split(".").slice(0, 3).join(".") : ""
            foreground: root.foreground
            fontFamily: root.fontFamily
            iconOpacity: root.live ? 1.0 : 0.5
            iconComponent: Component {
              Text {
                textFormat: Text.PlainText
                text: root.glyphGlasses
                color: !xreal.known || root.live ? root.foreground : root.urgent
                font.family: root.fontFamily
                font.pixelSize: Style.font.display
              }
            }
          }

          PlainText {
            visible: xreal.actionStatus !== "" || xreal.lastError !== ""
            width: parent.width
            text: xreal.actionStatus !== "" ? xreal.actionStatus : xreal.lastError
            color: xreal.lastError !== "" && (xreal.actionStatus === "" || xreal.actionStatus === xreal.lastError) ? root.urgent : root.dim
            font.pixelSize: Style.font.bodySmall
            wrapMode: Text.WordWrap
          }

          PanelSeparator { foreground: root.foreground }

          // ---------- Lenses: no getter for either, so these show what was last sent ----------
          Setting {
            width: parent.width
            title: "BRIGHTNESS"
            value: root.nudgeRow === root.rowBrightness ? String(Math.round(root.nudgeValue))
                 : brightnessSlider.dragging ? String(Math.round(brightnessSlider.liveValue))
                 : xreal.brightness >= 0 ? String(xreal.brightness) : "not set yet"
            row: root.rowBrightness

            PanelSlider {
              id: brightnessSlider
              bar: root.bar
              width: parent.width
              minimum: 0
              maximum: 9
              step: 1
              integer: true
              tickCount: 10
              opacity: xreal.brightness >= 0 || root.nudgeRow === root.rowBrightness ? 1.0 : 0.5
              value: root.sliderValue(root.rowBrightness)
              onReleased: function(v) { xreal.setBrightness(v) }
            }
          }

          Setting {
            width: parent.width
            title: "LENS TINT"
            row: root.rowTint
            Chips { width: parent.width; row: root.rowTint; labels: xreal.tintNames; selectedIndex: xreal.dimmer; onPicked: function(i) { xreal.setDimmer(i) } }
          }

          PanelSeparator { foreground: root.foreground }

          // ---------- Screen: read from the glasses ----------
          Setting {
            width: parent.width
            title: "SCREEN MODE"
            caption: "Anchor pins the screen in the room"
            row: root.rowMode
            enabled: root.live
            Chips { width: parent.width; row: root.rowMode; labels: xreal.modeNames; selectedIndex: xreal.mode; onPicked: function(i) { xreal.setMode(i) } }
          }

          Setting {
            width: parent.width
            title: "SCREEN SHAPE"
            value: xreal.display && xreal.display.present ? xreal.display.name + " " + xreal.display.mode : ""
            caption: xreal.switchingShape ? "Waiting for the display to come back in " + xreal.pendingShape + "…"
                   : "Changing it re-plugs the display, about 2 s"
            row: root.rowShape
            enabled: root.live && !xreal.busy
            Chips { width: parent.width; row: root.rowShape; labels: xreal.shapeNames; selectedIndex: xreal.shapeNames.indexOf(xreal.shape); onPicked: function(i) { xreal.setShape(xreal.shapeNames[i]) } }
          }

          Setting {
            width: parent.width
            title: "SCREEN SIZE"
            visible: xreal.sizeKnown
            value: root.nudgeRow === root.rowSize ? root.sizeText(root.nudgeValue, xreal.distance)
                 : sizeSlider.dragging ? root.sizeText(sizeSlider.liveValue, xreal.distance)
                 : root.sizeText(xreal.diagonal, xreal.distance)
            row: root.rowSize
            enabled: root.live

            PanelSlider {
              id: sizeSlider
              bar: root.bar
              width: parent.width
              minimum: xreal.sizeKnown ? xreal.glasses.diagonalMin : 0
              maximum: xreal.sizeKnown ? xreal.glasses.diagonalMax : 1
              step: 1
              value: root.sliderValue(root.rowSize)
              onReleased: function(v) { xreal.setDiagonal(v) }
            }
          }

          Setting {
            width: parent.width
            title: "DISTANCE"
            value: {
              var d = root.nudgeRow === root.rowDistance ? root.nudgeValue
                    : distanceSlider.dragging ? distanceSlider.liveValue : xreal.distance
              if (!xreal.hasState) return ""
              return d.toFixed(1) + " m · " + Math.round(xreal.inchesPerMetre() * d) + "\""
            }
            row: root.rowDistance
            enabled: root.live

            PanelSlider {
              id: distanceSlider
              bar: root.bar
              width: parent.width
              minimum: 1
              maximum: 10
              step: 0.1
              value: root.sliderValue(root.rowDistance)
              onReleased: function(v) { xreal.setDistance(v) }
            }
          }

          PanelSeparator { foreground: root.foreground }

          ToggleRow { width: parent.width }

          ActionRow {
            width: parent.width
            row: root.rowRecenter
            glyph: root.glyphRecenter
            title: "Recenter"
            subtitle: "Straight ahead becomes where you look  ·  C"
            onActivated: xreal.recenter()
          }

          ActionRow {
            width: parent.width
            visible: xreal.displayMismatch
            row: root.rowDisplay
            glyph: root.glyphMonitor
            title: "Match the display mode"
            subtitle: xreal.display && xreal.display.present
                      ? xreal.display.name + " runs " + xreal.display.mode + "; " + xreal.shape + " gives " + xreal.display.wanted
                      : ""
            urgentSubtitle: true
            onActivated: xreal.fixDisplay()
          }
        }
      }
    }
  }

  component PlainText: Text {
    textFormat: Text.PlainText
    color: root.foreground
    font.family: root.fontFamily
    font.pixelSize: Style.font.body
  }

  // A section header with the value on the right, a control under it, and an
  // optional caption; the whole block is one cursor row.
  component Setting: Column {
    id: setting
    property string title: ""
    property string value: ""
    property string caption: ""
    property int row: 0
    default property alias content: holder.data

    spacing: Style.space(6)
    opacity: enabled ? 1.0 : 0.45

    Item {
      width: parent.width
      implicitHeight: Math.max(header.implicitHeight, valueText.implicitHeight)

      PanelSectionHeader {
        id: header
        text: setting.title
        foreground: root.foreground
        fontFamily: root.fontFamily
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
      }

      PlainText {
        id: valueText
        text: setting.value
        color: root.dim
        font.pixelSize: Style.font.caption
        font.bold: true
        anchors.right: parent.right
        anchors.rightMargin: Style.space(6)
        anchors.verticalCenter: parent.verticalCenter
      }
    }

    CursorSurface {
      width: parent.width
      height: holder.childrenRect.height + Style.spacing.controlGap
      hasCursor: root.cursorActive && root.rowIndex === setting.row && setting.enabled
      foreground: root.foreground
      outline: true

      Item {
        id: holder
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Style.space(6)
        anchors.rightMargin: Style.space(6)
        anchors.verticalCenter: parent.verticalCenter
        height: childrenRect.height
      }

      HoverHandler {
        onHoveredChanged: if (hovered && setting.enabled) root.setCursor(setting.row)
      }
    }

    PlainText {
      visible: setting.caption !== ""
      width: parent.width
      text: setting.caption
      color: root.dim
      font.pixelSize: Style.font.caption
      wrapMode: Text.WordWrap
    }
  }

  // Pick-one chips of equal width, like the Display panel's scale pills.
  component Chips: Grid {
    id: chips
    property int row: 0
    property var labels: []
    property int selectedIndex: -1
    signal picked(int index)

    columns: Math.max(1, labels.length)
    spacing: Style.spacing.xs
    readonly property real cellWidth: labels.length > 0 ? (width - spacing * (columns - 1)) / columns : 0

    Repeater {
      model: chips.labels

      Button {
        required property string modelData
        required property int index
        width: chips.cellWidth
        text: modelData
        fontSize: Style.font.caption
        foreground: root.foreground
        fontFamily: root.fontFamily
        horizontalPadding: Style.spacing.xs
        verticalPadding: Style.spacing.controlPaddingY
        bordered: true
        enabled: chips.enabled
        selected: index === chips.selectedIndex
        hasCursor: root.cursorActive && root.rowIndex === chips.row && root.chipIndex === index && chips.enabled
        onClicked: chips.picked(index)
        onHovered: function(isHovered) {
          if (!isHovered || !chips.enabled) return
          root.setCursor(chips.row)
          root.chipIndex = index
        }
      }
    }
  }

  component ToggleRow: CursorSurface {
    id: toggleRow
    readonly property int row: root.rowStabilizer
    enabled: root.live
    opacity: enabled ? 1.0 : 0.45
    hasCursor: root.cursorActive && root.rowIndex === row && enabled
    foreground: root.foreground
    implicitHeight: toggleContent.implicitHeight + Style.spacing.rowPaddingX

    MouseArea {
      anchors.fill: parent
      hoverEnabled: true
      cursorShape: xreal.busy ? Qt.ArrowCursor : Qt.PointingHandCursor
      onEntered: if (toggleRow.enabled) root.setCursor(toggleRow.row)
      onClicked: if (toggleRow.enabled) xreal.setStabilizer(!xreal.stabilizer)
    }

    RowLayout {
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      anchors.leftMargin: Style.space(10)
      anchors.rightMargin: Style.space(6)
      spacing: Style.space(8)

      ColumnLayout {
        id: toggleContent
        Layout.fillWidth: true
        spacing: Style.space(1)

        PlainText { Layout.fillWidth: true; text: "Stabilizer"; elide: Text.ElideRight }
        PlainText {
          Layout.fillWidth: true
          text: "Smooths the smallest head shakes"
          color: root.dim
          font.pixelSize: Style.font.caption
          elide: Text.ElideRight
        }
      }

      ToggleSwitch {
        checked: xreal.stabilizer
        busy: xreal.busy
        interactive: false
        hasCursor: toggleRow.hasCursor
        foreground: root.foreground
        Layout.alignment: Qt.AlignVCenter
      }
    }
  }

  component ActionRow: CursorSurface {
    id: actionRow
    property int row: 0
    property string glyph: ""
    property string title: ""
    property string subtitle: ""
    property bool urgentSubtitle: false
    signal activated()

    hasCursor: root.cursorActive && root.rowIndex === row
    foreground: root.foreground
    implicitHeight: actionContent.implicitHeight + Style.spacing.rowPaddingX

    MouseArea {
      anchors.fill: parent
      hoverEnabled: true
      cursorShape: xreal.busy ? Qt.ArrowCursor : Qt.PointingHandCursor
      onEntered: root.setCursor(actionRow.row)
      onClicked: if (!xreal.busy) actionRow.activated()
    }

    RowLayout {
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      anchors.leftMargin: Style.space(10)
      anchors.rightMargin: Style.space(10)
      spacing: Style.space(8)

      PlainText {
        text: actionRow.glyph
        color: actionRow.urgentSubtitle ? root.urgent : root.foreground
        font.pixelSize: Style.font.icon
        Layout.alignment: Qt.AlignVCenter
      }

      ColumnLayout {
        id: actionContent
        Layout.fillWidth: true
        spacing: Style.space(1)

        PlainText { Layout.fillWidth: true; text: actionRow.title; elide: Text.ElideRight }
        PlainText {
          Layout.fillWidth: true
          text: actionRow.subtitle
          color: actionRow.urgentSubtitle ? root.urgent : root.dim
          font.pixelSize: Style.font.caption
          wrapMode: Text.WordWrap
        }
      }

      PanelActionButton {
        visible: actionRow.row === root.rowRecenter
        iconText: root.glyphRefresh
        tooltipText: "Read the glasses again  ·  R"
        foreground: root.foreground
        fontFamily: root.fontFamily
        enabled: !xreal.busy
        Layout.alignment: Qt.AlignVCenter
        onClicked: xreal.refresh(true)
      }
    }
  }
}
