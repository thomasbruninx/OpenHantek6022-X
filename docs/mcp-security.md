# MCP server: security model

The oscilloscope is a measurement instrument with high-impedance inputs, but the
server still gives a program control of a piece of lab equipment. Therefore:

## Controls that are implemented (and tested)

| Control | Behaviour |
|---|---|
| Disabled by default | Nothing listens until you enable it in the settings or start with `--mcp`. |
| Loopback only | Default bind address `127.0.0.1`. A non-loopback address needs an explicit checkbox; the server refuses to start on a non-loopback address without authentication. |
| Authentication | Bearer token (256 bit, random, generated on first use, constant-time comparison). Authentication can only be switched off together with read-only mode. Changing the token disconnects all clients. |
| DNS-rebinding protection | `Host` must be `localhost`, `127.0.0.1`, `::1` or the configured bind address; `Origin` (if present) must be a loopback origin. No CORS headers are sent, so browser pages cannot call the server. |
| Read-only mode | Only the read tools/resources work (device info, settings, capabilities, supported values). |
| Per-category permissions | *Allow instrument configuration*, *Allow waveform acquisition*, *Allow calibration output changes* are checked on every call (also inside `run_measurement_sequence`) and take effect immediately. |
| Input validation | Every tool has a JSON Schema (`additionalProperties: false`) that is enforced; values are additionally validated and rounded against the device capabilities. Invalid values are errors, not silently clamped. |
| Resource limits | Max request body 1 MiB, headers 16 KiB, 15 s to receive a request, tool-call timeout (default 30 s, configurable), at most 64 open connections, 8 sessions, 4 concurrent acquisition waits, max 20 steps in a sequence, 120 monitor points, at most 20 000 samples per response (configurable), captures in memory only: 32 captures / 64 MiB / 15 min. |
| Serialisation | Configuration, `autoset`, `single_capture`, `force_trigger` hold a lock; a second conflicting call returns `instrument_busy`. |
| Kill switch | *Disconnect all clients and disable remote control* cancels running operations, closes every connection, stops the server and stores `enabled=false`. |
| Audit | The activity log (settings page) records client, tool and arguments of every request, and denials. |
| No dangerous tools | There is no tool for shell commands, file system access, raw USB commands, firmware or calibration EEPROM writes. `export_capture` returns data in the response and rejects unknown parameters, so there are no paths to traverse. Nothing is sent to external services. |

## Things MCP cannot do or guarantee

* Software cannot move probes, change the physical x1/x10 switch on a probe, verify
  grounding or electrical safety. `probe_attenuation` only scales values; a wrong switch
  position gives wrong numbers (and, at x1, can be unsafe for the circuit or the scope).
  Tools that change it say so in their `warnings`.
* An agent with *configuration* permission can change ranges and the trigger; it cannot
  exceed what the hardware allows (the existing OpenHantek layer clamps hardware parameters).
* The calibration output (a square-wave output pin on the scope) can be changed only with its own permission.
  Never connect it to a circuit unless intended.

## Known limitations

* The bearer token is stored in clear text in the user's preference file (no keychain
  integration yet). Treat the file like an SSH key.
* The transport is plain HTTP on the loopback interface (no TLS). If you bind a non-loopback
  address, anyone on that network path can read the token: use an SSH tunnel or a TLS proxy instead.
* No rate limiting per client beyond the limits above.
* Server-to-client notifications (SSE, resource subscriptions) are not implemented; `GET /mcp` returns `405`.
* The security properties above were reviewed by the author and exercised by automated tests, not by an
  independent audit.
