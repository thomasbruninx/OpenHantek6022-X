# MCP tools and resources

Generated from the running server (`tools/list`); the same schemas are enforced at run time. All quantities use SI units: volts, seconds, hertz, samples per second.

Every tool result has `structuredContent` (a JSON object, also repeated as JSON text) and `isError`. Errors have `error.code`, `error.message` and `error.details`. Typical codes: `invalid_arguments`, `invalid_setting`, `permission_denied`, `instrument_busy`, `device_disconnected`, `acquisition_stopped`, `acquisition_timeout`, `no_trigger`, `stale_acquisition`, `capture_not_found`, `no_channel_data`, `unsupported_operation`, `timeout`, `cancelled`.

Permission column: **R** read-only tool, **C** needs *allow configuration*, **A** needs *allow acquisition*, **K** needs *allow calibration output*. In read-only mode only **R** tools work.


## Device and status

### `get_device_info`  
*Permission: R*

Model, serial number, firmware and application version, connection and calibration status, channels, bandwidth and key limits.

No parameters.

### `get_device_status`  
*Permission: R*

Connection state, whether acquisition is running, age of the latest frame, number of stored captures and the permissions granted to MCP clients.

No parameters.

### `get_device_capabilities`  
*Permission: R*

Hardware and OpenHantek capabilities: voltage ranges, sample rates, timebase range, couplings, trigger modes, bandwidth, logic analyser status and known limitations. Advertised hardware features are distinguished from features implemented by OpenHantek.

No parameters.

### `get_settings`  
*Permission: R*

All current instrument settings (channels, timebase, sample rate, trigger). Reflects changes made in the OpenHantek GUI as well.

No parameters.

### `get_channel_settings`  
*Permission: R*

Settings of one channel.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel name, e.g. CH1 |

### `get_supported_sample_rates`  
*Permission: R*

Selectable sample rates, separately for one and for two enabled channels.

No parameters.

### `get_supported_timebases`  
*Permission: R*

Selectable timebases (seconds per division, 10 divisions per screen) with the screen duration.

No parameters.

### `get_supported_voltage_scales`  
*Permission: R*

Selectable volts/division values for a channel at a given software probe attenuation (default: the current one), including the visible +-4 division range.

| Parameter | Type | Description |
|---|---|---|
| `channel` | string | Channel name; default CH1 |
| `probe_attenuation` | number [1…1000] | Probe attenuation to compute the scales for |


## Instrument configuration

### `configure_acquisition`  
*Permission: C*

Set timebase and/or sample rate and/or trigger mode and start or stop acquisition in one call.

| Parameter | Type | Description |
|---|---|---|
| `running` | boolean | true = start, false = stop continuous acquisition |
| `sample_rate_hz` | number [1…1000000000] | Sample rate in samples/second |
| `timebase_seconds_per_div` | number [1e-09…10] | Seconds per division |
| `trigger_mode` | string (auto, normal, single, roll) | Trigger mode |

### `configure_channel`  
*Permission: C*

Configure one channel in a single call. Returns the effective settings, rounding adjustments and warnings. 'probe_attenuation' is the SOFTWARE scaling and must match the physical x1/x10 switch on the probe, which software cannot change or verify.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `coupling` | string (DC, AC, dc, ac) | Input coupling |
| `enabled` | boolean | Enable or disable the channel |
| `inverted` | boolean | Invert the channel display |
| `offset_divs` | number [-4…4] | Vertical display offset in divisions (+-4) |
| `offset_volts` | number [-10000…10000] | Vertical display offset: the voltage represented by the 0 V line position, expressed in volts (offset_divs x volts_per_div) |
| `probe_attenuation` | number [1…1000] | Software probe attenuation, e.g. 10 for a x10 probe. 'probe_attenuation' is the SOFTWARE scaling and must match the physical x1/x10 switch on the probe, which software cannot change or verify. |
| `volts_per_div` | number [0.0001…100000] | Volts per division at the probe tip (hardware range x probe attenuation). Rounded to a supported value. |

### `configure_trigger`  
*Permission: C*

Configure the trigger in one call.

| Parameter | Type | Description |
|---|---|---|
| `level_volts` | number | Trigger level in volts at the probe tip |
| `mode` | string (auto, normal, single, roll) | Trigger mode |
| `position` | number [0…1] | Horizontal trigger position 0 (left) ... 1 (right) |
| `slope` | string (rising, falling, both) | Trigger slope |
| `smoothing` | integer [0…10] | Trigger noise smoothing 0..10 |
| `source` | string | Trigger source channel |

### `set_timebase`  
*Permission: C*

Set the horizontal timebase in seconds per division (10 divisions per screen). Rounded to the 1-2-5 grid.

| Parameter | Type | Description |
|---|---|---|
| `seconds_per_div` *(required)* | number [1e-09…10] | Seconds per division, e.g. 1e-6 for 1 us/div |

### `set_sample_rate`  
*Permission: C*

Request a sample rate in samples per second. OpenHantek normally derives the sample rate from the timebase, so the effective value is reported.

| Parameter | Type | Description |
|---|---|---|
| `sample_rate_hz` *(required)* | number [1…1000000000] | Samples per second |

### `set_voltage_scale`  
*Permission: C*

Set the vertical scale of a channel (volts per division, rounded to a supported range).

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `volts_per_div` *(required)* | number [0.0001…100000] | Volts per division at the probe tip |

### `set_probe_attenuation`  
*Permission: C*

Set the SOFTWARE probe attenuation factor of a channel. 'probe_attenuation' is the SOFTWARE scaling and must match the physical x1/x10 switch on the probe, which software cannot change or verify.

| Parameter | Type | Description |
|---|---|---|
| `attenuation` *(required)* | number [1…1000] | Probe attenuation factor, e.g. 10 |
| `channel` *(required)* | string | Channel, e.g. CH1 |

### `set_channel_enabled`  
*Permission: C*

Enable or disable a channel.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `enabled` *(required)* | boolean | true to enable |

### `set_channel_offset`  
*Permission: C*

Move the 0 V line of a channel vertically on the screen (display offset, not an input DC offset).

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `offset_volts` *(required)* | number [-10000…10000] | Display offset in volts (offset_divs x volts_per_div) |

### `set_coupling`  
*Permission: C*

Set the input coupling. AC coupling requires the hardware modification and the corresponding OpenHantek setting, otherwise an error is returned.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `coupling` *(required)* | string (DC, AC) | Coupling |

### `set_trigger_mode`  
*Permission: C*

Set the trigger mode.

| Parameter | Type | Description |
|---|---|---|
| `mode` *(required)* | string (auto, normal, single, roll) | auto, normal, single or roll |

### `set_trigger_source`  
*Permission: C*

Select the trigger source channel (must be enabled).

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel, e.g. CH1 |

### `set_trigger_level`  
*Permission: C*

Set the trigger level in volts (at the probe tip) for the trigger source or the given channel.

| Parameter | Type | Description |
|---|---|---|
| `channel` | string | Channel the level applies to (default: current trigger source) |
| `level_volts` *(required)* | number | Trigger level in volts |

### `set_trigger_slope`  
*Permission: C*

Set the trigger slope.

| Parameter | Type | Description |
|---|---|---|
| `slope` *(required)* | string (rising, falling, both) | rising, falling or both |

### `set_trigger_position`  
*Permission: C*

Set the horizontal trigger position (0 = left edge, 0.5 = centre, 1 = right edge).

| Parameter | Type | Description |
|---|---|---|
| `position` *(required)* | number [0…1] | 0..1 |

### `set_calibration_output`  
*Permission: K*

Set the frequency of the scope's built-in calibration square-wave output (if the device has one). Must be allowed in the MCP settings.

| Parameter | Type | Description |
|---|---|---|
| `frequency_hz` *(required)* | number [1…1000000] | Frequency in Hz; rounded to a supported value |

### `start_acquisition`  
*Permission: C*

Start continuous acquisition (same as the Start button in OpenHantek).

No parameters.

### `stop_acquisition`  
*Permission: C*

Stop acquisition (same as the Stop button in OpenHantek). The last frame stays available.

No parameters.

### `single_capture`  
*Permission: CA*

Arm a single-shot acquisition (trigger mode 'single'), wait for the trigger and return the waveform. The previous trigger mode is restored unless restore_trigger_mode is false.

| Parameter | Type | Description |
|---|---|---|
| `channels` | array/string | Channel name(s): 'CH1', 'CH2', ['CH1','CH2'] or 'both' |
| `downsample` | string (decimate, average, none) | Reduction when more samples than max_samples: decimate (default), average, none (paginate) |
| `max_samples` | integer [2…200000] | Maximum samples per channel in the response (capped by the server) |
| `restore_trigger_mode` | boolean | Restore the previous trigger mode afterwards (default true) |
| `start_sample` | integer [0…10000000] | First sample inside the window (pagination with downsample 'none') |
| `timeout_ms` | integer [100…60000] | Maximum wait for the trigger |
| `window` | string (screen, full) | 'screen' (the 10 divisions as displayed, trigger aligned) or 'full' record |

### `force_trigger`  
*Permission: CA*

OpenHantek has no hardware force-trigger. This tool emulates it: it switches to trigger mode 'auto' for one acquisition (untriggered data is returned if no event occurs) and restores the previous mode.

| Parameter | Type | Description |
|---|---|---|
| `channels` | array/string | Channel name(s): 'CH1', 'CH2', ['CH1','CH2'] or 'both' |
| `downsample` | string (decimate, average, none) | Reduction when more samples than max_samples: decimate (default), average, none (paginate) |
| `max_samples` | integer [2…200000] | Maximum samples per channel in the response (capped by the server) |
| `start_sample` | integer [0…10000000] | First sample inside the window (pagination with downsample 'none') |
| `timeout_ms` | integer [100…60000] | Maximum wait |
| `window` | string (screen, full) | 'screen' (the 10 divisions as displayed, trigger aligned) or 'full' record |


## Waveforms, images, export

### `capture_waveform`  
*Permission: A*

Acquire a fresh, coherent waveform (all channels from the same acquisition, with the settings and timestamp used) and return bounded, optionally downsampled samples in volts at the probe tip. Use capture_id from the result for further analysis.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use an existing capture instead of acquiring |
| `channels` | array/string | Channel name(s): 'CH1', 'CH2', ['CH1','CH2'] or 'both' |
| `downsample` | string (decimate, average, none) | Reduction when more samples than max_samples: decimate (default), average, none (paginate) |
| `fresh` | boolean | true (default): wait for a new coherent acquisition; false: use the latest one |
| `max_samples` | integer [2…200000] | Maximum samples per channel in the response (capped by the server) |
| `require_trigger` | boolean | Only accept an acquisition that was triggered |
| `start_sample` | integer [0…10000000] | First sample inside the window (pagination with downsample 'none') |
| `timeout_ms` | integer [100…60000] | Maximum wait for the acquisition |
| `window` | string (screen, full) | 'screen' (the 10 divisions as displayed, trigger aligned) or 'full' record |

### `get_latest_waveform`  
*Permission: A*

Return the most recent acquisition without waiting. Fails with stale_acquisition when running acquisition has not produced new data recently.

| Parameter | Type | Description |
|---|---|---|
| `channels` | array/string | Channel name(s): 'CH1', 'CH2', ['CH1','CH2'] or 'both' |
| `downsample` | string (decimate, average, none) | Reduction when more samples than max_samples: decimate (default), average, none (paginate) |
| `max_age_ms` | integer [10…600000] | Reject frames older than this while acquisition is running (default 5000) |
| `max_samples` | integer [2…200000] | Maximum samples per channel in the response (capped by the server) |
| `start_sample` | integer [0…10000000] | First sample inside the window (pagination with downsample 'none') |
| `window` | string (screen, full) | 'screen' (the 10 divisions as displayed, trigger aligned) or 'full' record |

### `get_waveform_info`  
*Permission: A*

Metadata of a stored capture (or the latest) without samples: timestamp, sample rate, trigger, clipping, settings used.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Capture id; default latest |

### `get_waveform_image`  
*Permission: A*

Render a labelled PNG of a capture (grid, axes, traces, trigger marker, scale, timebase, sample rate, statistics). Works without the GUI window. Returned as an MCP image.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Capture id; default: acquire a fresh one |
| `channels` | array/string | Channel(s) to draw |
| `fresh` | boolean | Acquire fresh data (default true unless capture_id is given) |
| `height` | integer [300…1600] | Image height in pixels |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |
| `width` | integer [400…2400] | Image width in pixels |
| `window` | string (screen, full) | screen or full |

### `capture_screenshot`  
*Permission: A*

PNG screenshot of the OpenHantek main window as the user sees it. (Use get_waveform_image for a GUI-independent plot.)

No parameters.

### `export_capture`  
*Permission: A*

Export a stored capture as CSV text, JSON (with full acquisition metadata) or PNG image. Data is returned in the response; no files are written and no filesystem paths are accepted.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Capture id; default latest |
| `format` *(required)* | string (csv, json, png) | csv, json or png |
| `max_rows` | integer [2…200000] | Maximum CSV rows (default and cap: server limit) |
| `start_sample` | integer [0…10000000] | First row (pagination) |


## Measurements

### `measure_signal`  
*Permission: A*

Measure voltage, timing and quality parameters of one channel from one coherent acquisition. Every value comes with unit, validity, method, warnings and limitations. Rise/fall time and overshoot are bandwidth- and sampling-limited and are flagged invalid (upper bound only) when the instrument cannot resolve them.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Analyse a stored capture; default: acquire a fresh one |
| `channel` *(required)* | string | Channel, e.g. CH1 |
| `fresh` | boolean | Acquire fresh data (default true unless capture_id is given) |
| `measurements` | array | Measurements to compute (default: all) |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |
| `window` | string (screen, full) | Analyse the 'full' record (default) or the displayed 'screen' window |

### `measure_phase_difference`  
*Permission: A*

Phase difference of channel B relative to channel A in degrees (positive = B lags A), derived from edge delay and the period of A.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use a stored capture |
| `channel_a` *(required)* | string | Reference channel, e.g. CH1 |
| `channel_b` *(required)* | string | Second channel, e.g. CH2 |
| `edge` | string (rising, falling) | Edge type used on both channels (default rising) |
| `fresh` | boolean | Acquire fresh data (default true) |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `measure_channel_delay`  
*Permission: A*

Time delay between an edge on channel A and the nearest edge on channel B (positive = B after A), e.g. clock to chip select.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use a stored capture |
| `channel_a` *(required)* | string | Reference channel, e.g. CH1 |
| `channel_b` *(required)* | string | Second channel, e.g. CH2 |
| `edge_a` | string (rising, falling) | Edge on channel A |
| `edge_b` | string (rising, falling) | Edge on channel B |
| `fresh` | boolean | Acquire fresh data (default true) |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `measure_pulse_width`  
*Permission: A*

Positive and/or negative pulse widths (mid-level to mid-level) with statistics.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Stored capture id |
| `channel` *(required)* | string | Channel |
| `fresh` | boolean | Fresh acquisition (default true) |
| `polarity` | string (positive, negative, both) | positive, negative or both |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `detect_edges`  
*Permission: A*

List edge times (relative to the trigger point if the capture was triggered, else to the start of the record) with the used thresholds. Useful to find missing or irregular edges.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Stored capture id |
| `channel` *(required)* | string | Channel |
| `edge` | string (rising, falling, both) | rising, falling or both (default both) |
| `fresh` | boolean | Fresh acquisition (default true) |
| `max_edges` | integer [1…2000] | Maximum edges returned |
| `threshold_volts` | number | Custom threshold; default: middle of the estimated low/high levels |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `analyse_frequency_spectrum`  
*Permission: A*

Amplitude spectrum (Hann window, DC removed): strongest peaks, harmonics of the fundamental and THD estimate, with frequency resolution and Nyquist limit.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Stored capture id |
| `channel` *(required)* | string | Channel |
| `fresh` | boolean | Fresh acquisition (default true) |
| `max_peaks` | integer [1…50] | Number of spectral peaks |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `analyse_power_supply_ripple`  
*Permission: A*

Analyse a DC rail: DC level, ripple (pp/RMS), dominant ripple frequencies, spikes, with pass/fail against the given limits. Honest about the 8-bit resolution of the scope; use a short probe ground spring for noise measurements.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Stored capture id |
| `channel` *(required)* | string | Channel connected to the supply rail |
| `fresh` | boolean | Fresh acquisition (default true) |
| `max_ripple_pp_volts` | number [0…] | Maximum acceptable ripple (peak to peak) |
| `nominal_voltage` | number | Nominal rail voltage, e.g. 5 |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |
| `tolerance_percent` | number [0.1…50] | Allowed deviation of the DC level (default 5) |


## Digital diagnostics and decoders

### `analyse_clock_signal`  
*Permission: A*

Check a clock against expectations: frequency, period, duty cycle, high/low levels, stability, overshoot/undershoot, with pass/fail/indeterminate per criterion and the measurement limitations (samples per period, bandwidth, resolution).

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use a stored capture instead of acquiring |
| `channel` *(required)* | string | Channel connected to the clock |
| `duty_cycle_tolerance_percent` | number [0.1…50] | Allowed duty-cycle deviation in percentage points (default 5) |
| `expected_duty_cycle` | number [0…1] | Expected duty cycle 0..1 (optional) |
| `expected_frequency_hz` *(required)* | number [0.001…1000000000] | Expected clock frequency, e.g. 2e6 |
| `expected_max_low_voltage` | number | Maximum acceptable low level, e.g. 0.4 |
| `expected_min_high_voltage` | number | Minimum acceptable high level, e.g. 2.4 (TTL VOH) or 3.5 |
| `frequency_tolerance_percent` | number [0.001…100] | Allowed frequency deviation in percent (default 1) |
| `fresh` | boolean | Acquire fresh data (default true) |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `analyse_digital_signal`  
*Permission: A*

Check a digital signal against logic thresholds: invalid/intermediate levels, noise on the levels, short pulses, possible ringing and contention. Causes are reported as hypotheses, not diagnoses. Input thresholds (VIL/VIH) and guaranteed output levels (VOL/VOH) are evaluated separately.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use a stored capture instead of acquiring |
| `channel` *(required)* | string | Channel to analyse |
| `fresh` | boolean | Acquire fresh data (default true) |
| `logic_family` | string (ttl, cmos5v, cmos3v3, cmos1v8, custom) | Logic family thresholds: ttl (Z80/NMOS/LS), cmos5v, cmos3v3, cmos1v8 or custom |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |
| `vih` | number | custom: minimum guaranteed input-high voltage |
| `vil` | number | custom: maximum guaranteed input-low voltage |
| `voh` | number | custom: minimum guaranteed output-high voltage |
| `vol` | number | custom: maximum guaranteed output-low voltage |

### `analyse_reset_signal`  
*Permission: A*

Analyse a reset line: assertion(s), duration against a minimum, release, unexpected extra pulses and the final state. Use a trigger on the reset edge and a timebase that covers the whole reset (the record is only 10 divisions long).

| Parameter | Type | Description |
|---|---|---|
| `active` | string (low, high) | Reset polarity: low (default) or high |
| `capture_id` | string | Use a stored capture instead of acquiring |
| `channel` *(required)* | string | Channel connected to the reset line |
| `fresh` | boolean | Acquire fresh data (default true) |
| `logic_family` | string (ttl, cmos5v, cmos3v3, cmos1v8, custom) | Logic family thresholds: ttl (Z80/NMOS/LS), cmos5v, cmos3v3, cmos1v8 or custom |
| `min_duration_seconds` | number [0…] | Minimum required reset duration |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |
| `vih` | number | custom: minimum guaranteed input-high voltage |
| `vil` | number | custom: maximum guaranteed input-low voltage |
| `voh` | number | custom: minimum guaranteed output-high voltage |
| `vol` | number | custom: maximum guaranteed output-low voltage |

### `analyse_bus_timing`  
*Permission: A*

Compare two signals from one acquisition: delay between assertions/de-assertions, overlap of the active periods and relative edge timing, including the instrument's timing resolution. Presets only label the pair and set default polarities (Z80 control signals are active low).

| Parameter | Type | Description |
|---|---|---|
| `active_a` | string (low, high) | Active level of A (default low for control signals, high for clock) |
| `active_b` | string (low, high) | Active level of B |
| `capture_id` | string | Use a stored capture instead of acquiring |
| `channel_a` *(required)* | string | First signal (reference), e.g. CH1 |
| `channel_b` *(required)* | string | Second signal, e.g. CH2 |
| `fresh` | boolean | Acquire fresh data (default true) |
| `relationship` | string (custom, clock_vs_opcode_fetch, mreq_vs_cs, rd_vs_oe, iorq_vs_wr, int_vs_ack) | Preset describing the pair (sets default polarities): custom, clock_vs_opcode_fetch, mreq_vs_cs, rd_vs_oe, iorq_vs_wr, int_vs_ack |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `decode_uart`  
*Permission: A*

Decode an asynchronous serial line from the analogue waveform: ASCII/hex bytes with timestamps, framing and parity errors, optional baud-rate estimation. The record is 10 divisions long: choose the timebase so a frame spans at least 3-4 samples per bit.

| Parameter | Type | Description |
|---|---|---|
| `auto_baud` | boolean | Estimate the baud rate from the shortest pulse (overrides baud_rate) |
| `baud_rate` | number [50…10000000] | Baud rate (default 9600) |
| `capture_id` | string | Use a stored capture instead of acquiring |
| `channel` *(required)* | string | Channel with the serial line (TX or RX) |
| `data_bits` | integer [5…9] | Data bits 5..9 (default 8) |
| `fresh` | boolean | Acquire fresh data (default true) |
| `inverted` | boolean | Inverted logic (idle low, e.g. RS-232 levels without a transceiver) |
| `parity` | string (none, even, odd) | none, even or odd |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `stop_bits` | number [1…2] | Stop bits 1, 1.5 or 2 |
| `threshold_volts` | number | Logic threshold (default: middle of the signal levels) |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `decode_spi`  
*Permission: A*

Decode SPI from SCK plus ONE data line (the 6022 has only two analogue channels: chip-select and the second data line cannot be captured at the same time). Words are grouped by bit count without CS framing.

| Parameter | Type | Description |
|---|---|---|
| `bit_order` | string (msb_first, lsb_first) | msb_first (default) or lsb_first |
| `bits_per_word` | integer [4…16] | Bits per word (default 8) |
| `capture_id` | string | Use a stored capture instead of acquiring |
| `clock_channel` *(required)* | string | Channel with SCK |
| `data_channel` *(required)* | string | Channel with MOSI or MISO (only one data line can be decoded with two analogue channels) |
| `fresh` | boolean | Acquire fresh data (default true) |
| `mode` | integer [0…3] | SPI mode 0..3 (CPOL/CPHA) |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |

### `decode_i2c`  
*Permission: A*

Decode I2C from SCL and SDA (both analogue channels): START/STOP, address with R/W, data bytes and ACK/NACK. Needs several samples per SCL period.

| Parameter | Type | Description |
|---|---|---|
| `capture_id` | string | Use a stored capture instead of acquiring |
| `fresh` | boolean | Acquire fresh data (default true) |
| `require_trigger` | boolean | Only accept a triggered acquisition |
| `scl_channel` *(required)* | string | Channel with SCL |
| `sda_channel` *(required)* | string | Channel with SDA |
| `timeout_ms` | integer [100…60000] | Acquisition timeout |


## Workflows

### `autoset`  
*Permission: CA*

Automatically find a sensible voltage range, offset, timebase (and thereby sample rate) and a rising-edge trigger for one channel. Bounded to 12 attempts and the request timeout. Leaves the instrument configured (visible in the GUI).

| Parameter | Type | Description |
|---|---|---|
| `channel` | string | Channel to set up (default CH1) |

### `find_signal`  
*Permission: CA*

Run autoset on each given channel (default: all) one after another and report which channels carry a signal. The last channel with a signal stays configured.

| Parameter | Type | Description |
|---|---|---|
| `channels` | array | Channels to probe (default all) |

### `wait_for_signal`  
*Permission: A*

Wait until a channel shows at least the given peak-to-peak amplitude (e.g. after the user powers the board), up to a timeout.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel |
| `min_peak_to_peak_volts` | number [0…] | Required amplitude (default 0.1 V) |
| `timeout_ms` | integer [100…120000] | Maximum wait (default 10000) |

### `wait_for_trigger`  
*Permission: A*

Wait for the next triggered acquisition (any trigger mode) and return its metadata and capture id. In 'auto' mode untriggered frames are not accepted.

| Parameter | Type | Description |
|---|---|---|
| `timeout_ms` | integer [100…120000] | Maximum wait (default 5000) |

### `monitor_signal`  
*Permission: A*

Sample a channel repeatedly for up to 60 s and return a time series (max 120 points) of frequency, peak-to-peak, mean and duty cycle plus min/max/mean/trend. Useful for drift, intermittent dropouts and warm-up behaviour.

| Parameter | Type | Description |
|---|---|---|
| `channel` *(required)* | string | Channel |
| `duration_seconds` | number [1…60] | Monitoring duration (default 10) |
| `interval_ms` | integer [100…10000] | Interval between acquisitions (default 500) |

### `compare_captures`  
*Permission: A*

Compare the same channel in two stored captures: statistics, frequency/duty differences, settings differences and the waveform difference (RMS at zero lag and best-correlation lag).

| Parameter | Type | Description |
|---|---|---|
| `capture_a` *(required)* | string | First capture id |
| `capture_b` *(required)* | string | Second capture id |
| `channel` | string | Channel (default CH1) |
| `channel_b` | string | Channel in capture B if different |

### `run_measurement_sequence`  
*Permission: R*

Run up to 20 other tools in order in one call (configure, capture, measure, decode, image). Permissions, validation and limits apply to every step. In arguments the string "$last_capture" is replaced by the most recent capture_id so that several measurements can use one coherent acquisition. No scripting, no recursion.

| Parameter | Type | Description |
|---|---|---|
| `include_image` | boolean | Append a waveform image of the last capture |
| `steps` *(required)* | array | Steps in order |
| `stop_on_error` | boolean | Stop at the first failing step (default true) |


## Resources

| URI | Description |
|---|---|
| `openhantek://device` | Model, firmware, connection and calibration status |
| `openhantek://device/capabilities` | Voltage ranges, sample rates, timebases, limits |
| `openhantek://settings` | Current instrument settings |
| `openhantek://channels/CH1` | Settings of CH1 |
| `openhantek://channels/CH2` | Settings of CH2 |
| `openhantek://captures/latest` | Most recent acquisition (bounded sample count) |
| `openhantek://measurements/latest` | Result of the most recent measure_signal call |
| `openhantek://documentation` | How to use this MCP server for debugging |
| `openhantek://captures/{capture_id}` | (template) a stored capture by id |

Captures are kept in memory only: at most 32 captures, 64 MiB, 15 minutes. Capture resources need *allow acquisition*.
