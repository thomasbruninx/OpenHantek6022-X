# OpenHantek6022-X – MCP integration: architecture

This document is the result of the repository investigation that preceded the
MCP implementation, and the resulting design. It is kept in sync with the code.

## 1. Findings: how OpenHantek is built

| Concern | Where | Notes |
|---|---|---|
| USB layer | `src/usb/` (`ScopeDevice`, `FindDevices`, `UploadFirmware`, `DeviceReconnectionSupervisor`) | libusb 1.0, one `ScopeDevice` per scope, hot-plug/re-bind handled by the supervisor. **Not touched by MCP.** |
| Acquisition engine | `src/hantekdso/hantekdsocontrol.*` (`HantekDsoControl`) + `capturing.*` (`CapturingThread`) | `HantekDsoControl` lives in its own `QThread` (`dsoControlThread`), the bulk-transfer loop in `CapturingThread`. Public *slots* (`setGain`, `setProbe`, `setTriggerMode`, `setRecordTime`, `enableSamplingUI`, …) are the supported control entry points. |
| Device description | `src/hantekdso/dsomodel.*`, `controlspecification.*`, `models/` | `ControlSpecification` lists gain steps, fixed sample rates, couplings, trigger modes, calibration-frequency steps. This is the source for *all* capability reporting. |
| Settings model | `src/dsosettings.*`, `scopesettings.h` (`DsoSettingsScope`) | One shared object, owned by `main()`, mutated from the GUI thread by the docks. |
| GUI → instrument | `src/docks/*`, `src/mainwindow.cpp` | Docks write into `DsoSettingsScope` and emit `…Changed` signals; `MainWindow` connects those to `HantekDsoControl` slots (queued, cross-thread) and `DsoWidget`. `MainWindow::settingsLoaded` re-pushes an entire `DsoSettingsScope` into all docks *and* into `HantekDsoControl::applySettings` – this is the same path used by *File → Open settings*. |
| Sample pipeline | `HantekDsoControl::samplesAvailable(DSOsamples*)` → `PostProcessing::input` (thread `postProcessingThread`) → `PPresult` (shared_ptr) → `processingFinished` | `PPresult` contains calibrated voltages (probe attenuation applied), sample interval, trigger index, clip flag, DC/AC/RMS/frequency/pulse widths computed by `SpectrumGenerator`. |
| Existing measurements | `src/post/spectrumgenerator.cpp`, `triggering.cpp` | DC, AC RMS, RMS, Vmin/Vmax, spectral peak frequency, THD, pulse widths. They are *display oriented*; MCP re-uses their data (samples, trigger index, flags) but needs more accurate edge-based measurements (rise time, duty, jitter) which are implemented in `mcp/dsp`. |
| Export | `src/exporting/` (CSV, JSON, PNG screenshot) | Exporters are file-dialog driven and GUI-bound. MCP generates CSV/JSON/PNG *in memory* from its own capture buffers so no file dialog or arbitrary path is involved. |
| Config dialog | `src/configdialog/` | Pages are plain `QWidget`s; adding an "MCP" page is straightforward. |
| Logic analyser | none | The 6022BL's logic-analyser mode needs different firmware (fx2lafw-like) and is **not** implemented in OpenHantek. MCP does not add a competing driver (see §7). |

### Threads

```
 GUI thread ──────── MainWindow, docks, DsoSettings, MCP server + instrument adapter
 dsoControlThread ── HantekDsoControl (settings → USB control transfers)
 CapturingThread ─── bulk transfers
 postProcessingThread PostProcessing → PPresult
 QThreadPool ─────── MCP measurement/diagnostic computations (pure functions on copies)
```

The MCP HTTP server and the instrument adapter run in the **GUI thread** (the
only thread that may touch `DsoSettings` and the docks). Networking is
non-blocking (`QTcpServer`), long operations (fresh capture, autoset) are
asynchronous state machines driven by Qt signals and timers; they never block
the event loop. Heavy DSP is copied to plain `std::vector`s and run on the
global `QThreadPool`, results are delivered back with a queued call.

## 2. Design

```
 MCP client (Claude Code / Desktop / Inspector)
        │  HTTP POST /mcp   (Streamable HTTP, JSON-RPC 2.0)
        ▼
 mcp::Server        – HTTP parsing, auth, Origin/Host checks, JSON-RPC dispatch,
        │             protocol negotiation, tools/resources, cancellation
        ▼
 mcp::Toolbox       – tool + resource definitions, JSON-Schema validation,
        │             permission checks (read-only, per-category), activity log
        ▼
 mcp::Instrument    – abstract interface (device info, capabilities, settings,
        │             patch/apply, run/stop, frames)           ← mock in tests
        ▼
 OpenHantekInstrument (src/mcp/) – adapter on DsoSettings + MainWindow + HantekDsoControl
        ▼
 existing OpenHantek core → USB scope
```

* `openhantek/mcp/` is a **static library with no dependency on the
  application** (only QtCore/QtNetwork/QtGui). It is what the automated tests
  link against, together with a synthetic `MockInstrument`.
* `openhantek/src/mcpbridge/` contains only the adapter, the settings page and the
  manager. It is excluded from the build when `-DENABLE_MCP=OFF`; with the
  option off none of the Qt Network code is compiled or linked and the
  application behaves exactly as before.

### GUI ⇄ MCP synchronisation

The adapter never clicks widgets and never scrapes the GUI. It edits the same
`DsoSettingsScope` the docks edit, then calls the same `MainWindow` code path
as *Open settings* (`applyRemoteSettings()` → `settingsLoaded` → docks refresh
and `HantekDsoControl::applySettings`). Therefore:

* MCP change → docks, scope display and `HantekDsoControl` update at once.
* GUI change → visible to MCP, because MCP *reads* `DsoSettingsScope` at the
  time of each request and snapshots it with every frame.

Run/stop uses `HantekDsoControl::enableSamplingUI`, which also drives the
Start/Stop button.

### Capture coherence

Every `PPresult` that leaves the post-processing thread is converted, in the GUI
thread, to an immutable `Frame` holding the samples, sample rate, trigger index
and a snapshot of the settings. `CaptureStore` keeps the latest frame plus a
bounded set of named captures (`capture-N`) with TTL and byte budget. A
*fresh* capture is the first frame that

1. arrived after the request,
2. has a settings fingerprint equal to the one requested, and
3. is at least *N* frames behind the last settings change (pipeline flush).

For `SINGLE` trigger mode the first such frame ends the wait. A timeout yields
a structured `no_trigger` / `stale_acquisition` error instead of old data.

### Security

Disabled by default; loopback only; a bearer token is required for every request (it can only be switched off together with
read-only mode). `Origin` must be absent or loopback and `Host` must be loopback (DNS-rebinding protection). Bounded request
size/time, bounded captures, no filesystem / shell / raw USB tools, no firmware access. See `docs/mcp-security.md`.

### Files

```
openhantek/mcp/                 library (Qt Core/Gui/Network only): instrument.h, dsp.*, schema.*, capturestore.*,
                                waveformimage.*, toolbox.* + tools_*.cpp, server.*, config.h
openhantek/src/mcpbridge/       application glue (only with ENABLE_MCP): openhantekinstrument.*, mcpmanager.*, mcpconfigpage.*
openhantek/tools/               openhantek-mcp-bridge (stdio <-> HTTP)
openhantek/tests/mcp/           mcp_tests, mock instrument, synthetic waveforms
```

## 3. MCP library decision

No C++ MCP SDK is both Qt6-friendly, GPL-compatible and dependency-free. The
protocol surface needed here (JSON-RPC 2.0 over HTTP POST, `initialize`,
`tools/*`, `resources/*`, `ping`, cancellation) is small. It is implemented
directly on `QTcpServer` + `QJsonDocument`, supporting protocol versions
`2025-06-18`, `2025-03-26` and `2024-11-05` (client's requested version is
echoed when supported, otherwise the newest is offered).

## 4. What can be reused unchanged / what was refactored

* Reused unchanged: USB, calibration, trigger search, sample conversion,
  post-processing, settings persistence.
* Small additions to existing files: `MainWindow::applyRemoteSettings()` (a few lines that reuse the "Open settings"
  path), the MCP page in the settings dialog, `main.cpp` wiring and a `--mcp` command line switch. The dialog and
  `main.cpp` parts are behind `OPENHANTEK_MCP` (`ENABLE_MCP`). The status indicator is created by the manager.

## 5. Tool/resource inventory

See `docs/mcp-tools.md`.

## 6. Build

`-DENABLE_MCP=ON` (default **ON**; the server still starts only if enabled in
the settings). Requires Qt6 `Network` (and `Test` for `-DBUILD_TESTING=ON`).
See `docs/mcp-setup.md`.

## 7. Logic analyser (6022BL)

The 6022BL's logic-analyser mode needs different firmware and a different data path (the 16-channel digital stream), which OpenHantek
does not implement. MCP therefore reports `logic_analyzer.advertised_by_hardware: true` and `supported_by_openhantek: false` and exposes no
digital-acquisition tools; simultaneous analogue + digital acquisition is not claimed. A future extension would need a driver-level
implementation in `src/usb` / `src/hantekdso` first.

## 8. Known limitations (hardware / upstream)

* Logic analyser mode of the 6022BL: not supported by OpenHantek → not exposed.
  Documented as future extension (needs a separate firmware & driver).
* Max 2 analogue channels, 30 MS/s (1 ch) / 15 MS/s (2 ch), ~20 MHz analogue
  bandwidth, 8-bit ADC. 2 MHz square waves are therefore measurable
  (7.5–15 samples/period) but rise-time and overshoot are bandwidth/sampling
  limited – every such measurement reports that limitation.
* No hardware "force trigger"; `force_trigger` is emulated by one AUTO-mode
  acquisition and the previous mode is restored.
* Physical probe switch (×1/×10), grounding and probe placement cannot be
  controlled or verified by software.
