# MCP server: practical examples

The agent talks to the tools; the examples show the calls (`tools/call` arguments) and the
interesting parts of the results. You can watch every step in the normal OpenHantek window.
Always read `warnings`, `valid` and `limitations`: the scope has 8-bit resolution, about 20 MHz bandwidth and
30 MS/s (one channel) or 15 MS/s (two channels).

## 1. Z80 homebrew computer: is the clock 2 MHz?

The agent first discovers the instrument and then asks you to connect CH1 (x10 probe, probe
switch on x10, short ground spring) to the Z80 CLK pin.

```text
get_device_info             -> model "DSO-6022BL", firmware "0210", connected: true
get_device_capabilities     -> analog_bandwidth_hz 2e7, max 30 MS/s single channel, 15 MS/s two channels
```

One call per setting, or everything in one sequence. A single acquisition is used for all measurements
by passing the `capture_id` of the capture:

```jsonc
// run_measurement_sequence
{ "steps": [
  { "tool": "configure_channel", "arguments": { "channel": "CH1", "enabled": true, "probe_attenuation": 10, "volts_per_div": 1.0, "coupling": "DC" } },
  { "tool": "set_channel_enabled", "arguments": { "channel": "CH2", "enabled": false } },   // single channel = 30 MS/s
  { "tool": "set_timebase", "arguments": { "seconds_per_div": 1e-6 } },
  { "tool": "configure_trigger", "arguments": { "source": "CH1", "level_volts": 2.5, "slope": "rising", "mode": "auto" } },
  { "tool": "capture_waveform", "arguments": { "channels": ["CH1"], "max_samples": 20 } },
  { "tool": "analyse_clock_signal", "arguments": { "channel": "CH1", "capture_id": "$last_capture",
        "expected_frequency_hz": 2e6, "expected_min_high_voltage": 2.4, "expected_max_low_voltage": 0.4,
        "expected_duty_cycle": 0.5, "frequency_tolerance_percent": 1 } }
], "include_image": true }
```

The result contains, per criterion, `pass` / `fail` / `indeterminate`:

```jsonc
{ "overall": "pass",
  "criteria": [
    { "criterion": "frequency", "status": "pass", "measured": 2000010.0, "expected": 2000000.0,
      "detail": "0.0005 % deviation (tolerance +-1 %, statistical uncertainty +-0.003 %, excludes the scope's sample-clock accuracy)" },
    { "criterion": "period", "status": "pass", "measured": 4.99998e-7, "expected": 5e-7 },
    { "criterion": "high_level", "status": "pass", "measured": 4.9, "expected": 2.4 },
    { "criterion": "low_level", "status": "pass", "measured": 0.1, "expected": 0.4 },
    { "criterion": "duty_cycle", "status": "pass" },
    { "criterion": "stability", "status": "pass" } ],
  "measured": { "overshoot_percent": 4.2, "undershoot_percent": 0.0, "...": "..." },
  "limitations": [ "15.0 samples per period at 3e+07 S/s.", "Probe loading and ground-lead inductance can add ringing/overshoot ...", "Rise time could not be resolved ...: only an upper bound is available." ],
  "recommendations": [ "Next: probe the first consumer of the clock (e.g. CPU CLK pin vs. oscillator output) ..." ] }
```

With two channels enabled the rate drops to 15 MS/s, which is 7.5 samples per period at 2 MHz;
the tool then adds *Disable the other channel ...* to its recommendations. Rise time and overshoot of a 2 MHz
CMOS/NMOS clock are often at or beyond what the scope can resolve; the result says so instead of giving a
precise-looking number (`valid: false`, `bound: "upper_bound"`).

The agent then asks you to move the probe (for example to the crystal oscillator output) and
repeats `capture_waveform`/`analyse_clock_signal` without any manual setting change.

## 2. Reset line

```jsonc
{ "tool": "configure_trigger", "arguments": { "source": "CH1", "level_volts": 2.5, "slope": "falling", "mode": "normal", "position": 0.2 } }
{ "tool": "set_timebase",      "arguments": { "seconds_per_div": 20e-3 } }
// press the reset button, or use wait_for_trigger first
{ "tool": "analyse_reset_signal", "arguments": { "channel": "CH1", "active": "low", "min_duration_seconds": 0.05, "logic_family": "ttl" } }
```

Reports each assertion with start and duration, whether it meets the minimum, extra pulses (bounce) and the final
state. If the record ends while reset is still asserted, the status is `indeterminate`.

## 3. Is the net a valid logic level? (bus contention hunting)

```jsonc
{ "tool": "analyse_digital_signal", "arguments": { "channel": "CH1", "logic_family": "ttl" } }
```

Returns the fractions of time in the low/high/forbidden zones, noise on the levels, short pulses and possible
ringing, and a list of `hypotheses`, each marked `"unconfirmed hypothesis"` (e.g. "floating/tri-stated input or bus
contention"). VIL/VIH and VOL/VOH are evaluated separately; supply your datasheet values with `logic_family: "custom"`.

## 4. Timing between two signals (/RD versus /CS)

```jsonc
{ "tool": "analyse_bus_timing", "arguments": { "channel_a": "CH1", "channel_b": "CH2", "relationship": "rd_vs_oe", "active_a": "low", "active_b": "low" } }
```

Returns the delay between the start and end of the active periods, the overlap and the timing resolution (one
sample interval, 33 ns at 30 MS/s, 66 ns at 15 MS/s). Skew between the two channels is not characterised.

## 5. Power-supply ripple

```jsonc
{ "tool": "analyse_power_supply_ripple", "arguments": { "channel": "CH1", "nominal_voltage": 5.0, "tolerance_percent": 5, "max_ripple_pp_volts": 0.1 } }
```

Pass/fail/indeterminate for the DC level and ripple. If the ripple is only a few ADC steps (1 LSB = 8 div / 256) the result
says it cannot be resolved (`ripple_resolvable: false`) and suggests a smaller V/div or AC coupling.

## 6. Serial console on the UART

```jsonc
{ "tool": "set_timebase", "arguments": { "seconds_per_div": 2e-3 } }          // 20 ms record = ~190 bit times at 9600 baud
{ "tool": "configure_trigger", "arguments": { "source": "CH1", "level_volts": 2.5, "slope": "falling", "mode": "auto" } }
{ "tool": "decode_uart", "arguments": { "channel": "CH1", "baud_rate": 9600 } }     // or "auto_baud": true
```

Returns `text`, `hex`, per-frame timestamps and framing/parity errors. At least ~3 samples per bit are needed.

## 7. Let the instrument find a setup

```jsonc
{ "tool": "autoset", "arguments": { "channel": "CH1" } }       // bounded to 12 attempts, shows the steps it took
{ "tool": "monitor_signal", "arguments": { "channel": "CH1", "duration_seconds": 20, "interval_ms": 500 } }
```
