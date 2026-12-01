# MCP server: testing

## Automated tests (no hardware)

```bash
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix)" -DBUILD_TESTING=ON
cmake --build build --target mcp_tests
QT_QPA_PLATFORM=offscreen build/openhantek/tests/mcp/mcp_tests     # or: ctest --test-dir build
```

`mcp_tests` has 67 test functions. Waveforms come from `tests/mcp/synth.h`, the instrument from
`tests/mcp/mockinstrument.h` (implements `Mcp::Instrument`, timer driven frames, 8-bit quantisation and clipping).

| Area | Tests |
|---|---|
| Measurements on synthetic signals | 2 MHz and 4 MHz square wave, 1 kHz calibration waveform, stable 5 V DC, noisy DC, no signal, too few samples, duty cycles 10/25/75 %, overshoot, resolvable and unresolvable rise time (sampling/bandwidth limited → `valid:false`), missing pulse / irregular edges, spectrum peak, delay and phase, logic-family thresholds, UART 9600 baud (8N1, even parity, inverted, wrong baud, auto-baud), SPI, I2C, active-low reset pulse |
| Protocol | initialize/version negotiation, capabilities, session id, ping, tools/list (all 55 tools incl. every tool named in the specification, each with schema), resources/list/read/templates, unknown method/tool (`-32601`/`-32602`), parse errors, batches, unknown session, unsupported protocol header |
| Security | missing/wrong/foreign token, Origin and Host validation, oversize body (`413`), wrong content type, `GET` → `405`, read-only mode, permission toggles, authentication cannot be disabled with remote control, refusal to start insecurely |
| Instrument control | device tools, schema validation errors, rounding of volts/div and timebase with `adjustments`, software probe attenuation warning, unsupported coupling / out-of-range values → clear errors, GUI change visible to MCP (`simulateGuiChange`), MCP change reaches the instrument |
| Acquisition | coherent fresh capture (settings snapshot + timestamp, frames discarded after a settings change), downsampling, pagination, bounded capture store, stopped acquisition → `acquisition_stopped`, trigger timeout, `wait_for_signal`, single capture + mode restore, emulated force trigger, request cancellation (`notifications/cancelled`), concurrent captures and serialised configuration, device disconnect during acquisition, PNG image (content type, size), CSV/JSON/PNG export, no path parameters |
| Diagnostics | Z80-style clock analysis (2 MHz pass; wrong expectation fail; absent clock fail), clipping flag, digital levels with hypotheses, supply ripple, reset analysis, two-channel delay/phase/bus timing, UART tool, measurement sequence with `$last_capture`, autoset, compare, monitor, find_signal |
| Lifecycle | disconnect all clients, graceful stop with a pending request, restart |

The suite was also run under AddressSanitizer (`-fsanitize=address`): no errors (this found and
fixed a use-after-free during shutdown). `-DENABLE_MCP=OFF` was built to confirm the application
still builds without the feature and links no Qt Network.

## Manual end-to-end tests that were performed

Using a small HTTP client script against the real application (`OpenHantek --mcp`):

* **Demo mode** (no hardware): all workflow steps through `initialize` → configuration → capture →
  measurement → image → window screenshot → autoset. The GUI showed the configured channel/timebase
  and the MCP status indicator; the measured values equalled OpenHantek's own (1 kHz, 4 Vpp).
* **Real Hantek DSO-6022BL (FW 0210) on an Apple-silicon Mac**: device info, capabilities, configuration,
  start, fresh capture, measurement, image, screenshot and autoset worked. A 1 kHz signal on CH1 was
  measured at 1000.005 Hz / 2.14 Vpp, agreeing with the GUI. This only shows that the hardware path works;
  it is **not** a validation of measurement accuracy, and the Z80 scenario itself was not run (no Z80
  board was connected).
* **stdio bridge**: initialize, tool call and the "server not reachable" error path.

## Not tested / open

* **MCP Inspector** and **Claude Code / Claude Desktop as real clients**: not run (downloading the Inspector and
  starting a model session were not done without your approval). The `claude mcp add` flags were checked
  against the CLI help of Claude Code 2.1.330. To test interoperability yourself:
  `npx @modelcontextprotocol/inspector` (see `mcp-setup.md`) or `claude mcp add ...` then `/mcp` in Claude Code.
* The MCP settings page (Qt widgets) compiles and is wired in, but its layout was not inspected visually.
* Windows and Linux builds, DDS120/other scope models, and device unplug/replug during an MCP acquisition on real
  hardware (only simulated).
* Measurement accuracy against a calibrated reference.
