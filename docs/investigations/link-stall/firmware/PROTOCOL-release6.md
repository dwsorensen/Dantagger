# TDC firmware protocol (release 6, design version 0x54440006)

This is the host ↔ FPGA contract for `6_tdc` (and `5_tdc`, design
0x54440005: release 6 differs only as below). Releases 1 (`1_tdc`, design
0x54440001), 2 (`2_tdc`, 0x54440002), 3 (`3_tdc`, 0x54440003) and 4
(`4_tdc`, 0x54440004) are frozen; their contracts are this file at git tags
`release-1` … `release-4` (`releases/`).

**Release 6 = release 5 with the FT601 bus at 50 MHz** (a timing experiment
on the link stall). Commands, responses, DATA, fields and bus behaviour are
release 5's; the differences are:

- the FT601 must be configured for a **50 MHz FIFO clock** (FTDI's FT60X
  configuration tool). Releases 1–5 need **66.67 MHz**. An image paired with
  the other clock keeps the bus released and answers nothing (the FPGA
  accepts only the FT clock it was built for); nothing is driven, so the
  mismatch is safe, and changing the FT601's clock (or the image) fixes it;
- every field counted in FT cycles (102–105, 115–116, 118, 119) counts
  **20 ns** cycles (releases 1–5: 15 ns); times stay times (10 ms partial
  command, 1 ms flush, 0.5 s stall);
- design version 0x54440006.

Release 5 is release 4 plus two ways out of a **link stall** (the FT601
refusing data, §4): a **STOP always gets through** (§3.1, §3.5): during a
stall the FPGA keeps reading commands, and a STOP ends the run at once
instead of waiting for its data to drain; and **RESET_USB** (0x50, §2.4)
pulses the FT601's reset pin. New: response fields 119–124 and a new
meaning of field 118 (§4; 125 fields, 500 bytes). Outside a stall, commands,
DATA and the bus behaviour are release 4's.

Release 4 added the **link-stall indicator**: response fields 113–118 and
the stall LED display (§5).

Earlier releases (unchanged here): release 2 changed the LVDS readout (LCLKIN up to 250 MHz, DDR, 500 MS/s sampling, 8 ns coarse
time, fields 108–110). Release 3 adds **compact records**: a run started with
START flag bit 0 sends 32-bit words instead of 64-bit records (§3.4), so the
FT601 link carries about twice as many events. 64-bit runs are unchanged.
Also new in release 3: response fields 111–112 (§4) and an event FIFO of
16384 records (was 8192). Hosts tell the releases apart by field 1 of any
response; only `../Dantagger` speaks compact records (releases 3–6).

It covers both modes:

- **Configuration mode** (the default): comparator control (as in
  `../Comparator_Control/PROTOCOL.md`), TDC-GPX2 configuration with readback,
  TMP117 temperature, and the LVDS link controls and diagnostics.
- **Streaming mode**: time-tagged GPX2 events from the four STOP channels,
  sent to the host in DATA frames.

## 1. Envelope and link

The envelope and link rules are Test_project protocol v1 unchanged
(`../Test_project/PROTOCOL_AND_TESTS.md` §1, §8 and §10):

- fixed 4096-byte frames, magic `AU2FT601`, version 1, little-endian;
- CRC-32/ISO-HDLC trailer over bytes 0–4091;
- the FPGA silently drops (and counts as discarded) any COMMAND frame with:
  - a bad magic, version or type, or a length other than 4096;
  - a nonzero offset/seed/flags/timestamp header word;
  - BE ≠ 1111 on any word, or a CRC error;
  - a partial frame idle for 10 ms;
- one command outstanding; every accepted frame gets exactly one RESPONSE;
- the release-10 arbitration: no frame takes the bus while TXE_N is high,
  and at least 16 released FT cycles follow every DATA frame (128 after every
  8th DATA frame), so a waiting command is read at a frame boundary even under
  back-pressure, including by an FT601 that presents it only after WR_N has
  been high for up to 128 cycles (the hypothesis behind Test_project's
  release-9 STOP finding).

The FT601 must be in its recorded configuration: 245 mode, 1 channel,
66.67 MHz (release 6: 50 MHz). The FPGA drives DATA/BE only to answer a CRC-valid COMMAND or to
send the DATA of a run that a CRC-valid START began.

Words are numbered from the start of the frame (word 0 = bytes 0–3).

## 2. Commands

Header word 10 is the opcode; word 12 is the valid payload length in bytes.
Payload words (u32) start at word 16. Every payload word at or after the
valid length must be zero, otherwise BAD_ARGUMENT. Run ID (words 4–5) and
transaction ID (words 6–7) are echoed in the response.

| Opcode | Name | Length | Payload (u32 words) | Allowed while streaming |
|---|---|---|---|---|
| 1 | START | 8 | window µs (0 = until STOP), flags (bit 0 compact records, §3.4; bits 31:1 must be 0) | no (BUSY) |
| 2 | STOP | 0 | – | yes |
| 3 | STATUS | 0 | – | yes |
| 6 | SET_LEDS | 4 | Au LED mask ≤ 0xFF | no |
| 0x20 | SET_THRESHOLDS | 20 | channel mask, code ch1..ch4 | no |
| 0x21 | SET_HYSTERESIS | 20 | channel mask, wiper ch1..ch4 | no |
| 0x22 | SET_LED1 | 16 | red, green, blue, current | no |
| 0x23 | SET_LED2 | 4 | on-mask | no |
| 0x24 | PROBE | 0 | – | no |
| 0x25 | READBACK | 0 | – | no |
| 0x30 | GPX_CONFIGURE | 20 | GPX2 registers 0–16, packed (below) | no |
| 0x31 | GPX_READ_CONFIG | 0 | – | no |
| 0x32 | GPX_RESET | 0 | – | no |
| 0x33 | GPX_INIT | 0 | – | no |
| 0x34 | GPX_READ_RESULTS | 0 | – | no |
| 0x40 | LVDS_SET | 20 | enable, divider code, bit phase, SDO taps, FRAME taps | no |
| 0x41 | LVDS_PHASE | 4 | target phase step | no |
| 0x42 | LINK_TEST | 4 | window in lclk_rx cycles (8 ns) | no |
| 0x50 | RESET_USB | 4 | 0x55534252 (release 5, §2.4; no response) | yes |
| other | – | – | – | BAD_COMMAND |

The comparator commands (0x20–0x25) and SET_LEDS are exactly those of
Comparator_Control release 1, including `DAC_CODE_MAX` = 41953 and the
argument rules (`../Comparator_Control/PROTOCOL.md`).

**Response status** (header word 13). When several apply, the first in this
list wins: BAD_COMMAND, BAD_ARGUMENT, BUSY, NOT_READY, DEVICE_ERROR.

| Code | Name | Meaning |
|---|---|---|
| 0 | OK | – |
| 1 | BAD_COMMAND | unknown opcode |
| 2 | BAD_ARGUMENT | bad length, value or nonzero padding; nothing is done |
| 3 | BUSY | the command is not allowed while streaming; nothing is done |
| 5 | DEVICE_ERROR | the operation ran, but a device NACKed, an ID or readback did not match, or a bus timed out |
| 6 | NOT_READY | START: the GPX2 is not measuring with a verified configuration, or LCLKIN is off, or the LVDS clocks are not locked, or (compact) the capture format does not allow compact records. GPX_INIT: the configuration is not verified. Nothing is done. |

### 2.1 GPX_CONFIGURE (0x30)

Payload: the 17 configuration bytes, register r in byte r of the payload
(word 16 + r/4, bits 8·(r mod 4) and up). Word 20 bits 31:8 must be zero.

The FPGA rejects the command (BAD_ARGUMENT, nothing is sent to the GPX2)
unless every board rule and every fixed bit holds:

| Register | Rule | Reason |
|---|---|---|
| 0 | bit 4 `PIN_ENA_REFCLK` = 1 | REFCLK comes from the LMK1D1204 |
| 1 | bits 7:6 `HIGH_RESOLUTION` ≠ 3; bits 5:4 `CHANNEL_COMBINE` ≠ 3 | undefined codes |
| 3–5 | `REFCLK_DIVISIONS` ≥ 1 and ≤ 2^stop_bits − 1 | datasheet rule for LVDS output |
| 5 | bits 7:4 = 0000 | fixed (ams) |
| 6 | bits 7:5 = 110, bits 3:0 = 0000 | fixed (ams); bit 4 `LVDS_TEST_PATTERN` is free |
| 7 | bit 7 `REFCLK_BY_XOSC` = 0; bit 6 = 1; bits 3:0 = 0011 | board rule; fixed (ams) |
| 8–15 | = A1 13 00 0A CC CC F1 7D (hex) | fixed (ams) |
| 16 | = 00 | `CMOS_INPUT` = 0 (every input is LVDS); fixed bits 0 |

`stop_bits` is 14, 16, 18 or 20 from register 2 bits 4:3. Release 2 accepts
`LVDS_DOUBLE_DATA_RATE` (register 2 bit 5) = 1 (release 1 refused it).

The operation (GPX2 SPI, mode 1, 1 MHz, every access starts with an SSN
high pulse):

1. `spiopc_power` (0x30), then wait 1 ms. The GPX2 stops and resets its
   configuration.
2. `spiopc_write_config` + 0 (0x80), then registers 0–16.
3. `spiopc_read_config` + 0 (0x40), read 17 bytes, compare.
4. Only if all 17 match: `spiopc_init` (0x18), wait 1 ms, then read the
   configuration again and compare (INIT must preserve it).
5. Sample PARITY and INTERRUPT.

Status is OK only if both readbacks matched; otherwise DEVICE_ERROR. The
GPX2 state flags (field 38) record the outcome. A successful CONFIGURE also
sets the capture format (field 61) from register 2: the widths and SDR/DDR.

### 2.2 Other GPX2 commands

| Command | SPI | Notes |
|---|---|---|
| GPX_READ_CONFIG | 0x40, 17 bytes | compares with the last written configuration (mismatch mask, field 39); DEVICE_ERROR on a mismatch; does not change the state flags |
| GPX_RESET | 0x30, wait 1 ms | clears configured / verified / measuring and the capture format |
| GPX_INIT | 0x18, wait 1 ms | NOT_READY unless the configuration is verified; restarts the measurement and resets the reference index |
| GPX_READ_RESULTS | 0x68 (`spiopc_read_results` + 8), 24 bytes | result registers 8–31 into fields 50–55. The datasheet requires LVDS readout to be off (PIN_ENA_LVDS_OUT = 0 or no LCLKIN) for SPI readout; the FPGA does not enforce this. An empty channel reads 0xFFFFFF. |

PARITY (field 38 bit 3) is "the sum of all configuration bits is even (0)
or odd (1)". The FPGA also reports the parity it computes from the last
readback (bit 4). It does not fail an operation on a parity difference.

### 2.3 LVDS link controls

The FPGA generates LCLKIN itself and samples SDO1–4 and FRAME1–4 with its
own clock. It never clocks data with LCLKOUT (that pin is in another bank);
it only samples it for diagnostics. The sampling point is set by the host.

Clocking (build constants, response fields 108–110; the 250 MHz build):
F = 250 MHz. LCLKIN = F / 2^code. Every lane (and LCLKOUT) is sampled on both
edges of an F clock (ISERDESE2), i.e. every 2 ns, four samples per lclk_rx
cycle (F/2 = 125 MHz, 8 ns). The GPX2 sends one bit per LCLK period (SDR) or
two (DDR, register 2 bit 5), so a bit lasts N = 2^(code + (DDR ? 0 : 1))
samples: 1 (250 MHz DDR) … 16 (31.25 MHz SDR).

- **LVDS_SET (0x40)**, payload:
  - word 0: LCLKIN enable, 0 or 1. LCLKIN is tri-stated (both legs high
    impedance) from configuration until enabled, and again when disabled.
  - word 1: divider code 0–3: LCLKIN = 250, 125, 62.5 or 31.25 MHz.
  - word 2: bit phase 0–15: the deserializer keeps the samples whose index
    (counted from the LVDS clock lock) is ≡ bit phase (mod N); values ≥ N
    are taken mod N.
  - word 3: IDELAY taps for SDO1..SDO4, one byte each (byte c = channel c+1), 0–31.
  - word 4: IDELAY taps for FRAME1..FRAME4, likewise.

  Each tap is 78 ps (IDELAYE2, 200 MHz reference). Applying settings
  restarts the deserializers. The sample count and the LCLKIN divider both
  run freely from the LVDS clock lock, so a bit phase keeps its meaning
  across LVDS_SET (LCLKIN off and on, other dividers) as long as the phase
  (below) is the same. Every LCLKIN level lasts at least 2 ns: LCLKIN never
  exceeds 250 MHz, also while the divider changes.

- **LVDS_PHASE (0x41)**, payload: the target phase step 0–223. The
  sampling clocks' phase is moved (MMCM fine phase shift, up or down, never
  wrapping) until it is that many steps of 1/56 VCO period (17.857 ps)
  behind the lock position; 224 steps are one 4 ns period of F (two
  samples). The current step is in field 58. The sampling instant within a
  bit is (bit phase mod N) × 2 ns + phase × 17.857 ps, so phases 0–111 with
  every bit phase cover one bit; the host calibrates that way.

- **LINK_TEST (0x42)**, payload: a window of 1 … 100,000,000 lclk_rx cycles
  (8 ns). The FPGA clears the link counters, counts for the window, and
  returns them (fields 62–90). It does not change the GPX2 configuration:
  to test with the GPX2 test pattern, configure with `LVDS_TEST_PATTERN` = 1
  first. Counters per channel c (lanes SDO c+1 and FRAME c+1):
  - frames: complete frames decoded (a frame starts where FRAME rises);
  - good: frames whose FRAME pattern is exactly 8 high bits then low, and
    whose reference index and stop result equal the datasheet test pattern
    truncated to the configured widths (reference index 0xF0CCAA, stop result
    0x0AACF0);
  - bad pattern: frames with a correct FRAME pattern but other data;
  - structure errors: FRAME bits that broke the pattern (a frame is
    abandoned there; a FRAME rise at that bit starts a new frame);
  - SDO ones, FRAME ones: decoded bits that read 1 (shows a lane is alive
    or stuck).

  The LCLKOUT histogram counts, for each of 8 slots (slot = sample index
  mod 8, every sample of LCLKOUT, 2 ns apart), how many samples read 1. At
  250 MHz LCLKOUT the even and odd slots show its two halves.

Frames are decoded only while a capture format is valid (after a successful
GPX_CONFIGURE).

### 2.4 RESET_USB (0x50, release 5)

Resets the FT601 through its RESET_N pin. Argument 0 must be 0x55534252,
otherwise BAD_ARGUMENT (answered as usual). With the right argument there is
**no response**: the FPGA releases the FT601 bus (1 ms), drives FT_RESET_N
low for 10 ms and keeps the bus released 1 ms longer, all timed from the Au
oscillator; then it waits for the FT clock as after an unplug. The FT601
drops off USB and enumerates again, so the host closes the device, waits for
it to reappear (a few seconds at most) and reopens it. The run, if any,
ends without a final response (as when the link is lost, §3.1); the stall
record (fields 113–119) and field 123 survive; the command counters (fields
3–4) and field 120 restart. RESET_USB is accepted at any time, also while
streaming and during a stall, when no other command would be answered.
At most one reset per second: a RESET_USB within 1 s of the end of the last
reset sequence is counted (field 123) but does nothing. The FPGA never
resets the FT601 on its own.

## 3. Streaming

### 3.1 Run control

- **START** (configuration mode only; BUSY while streaming). Rejected
  with NOT_READY unless the GPX2 is measuring with a verified configuration,
  LCLKIN is enabled, and the LVDS clocks and IDELAYCTRL are ready; a compact
  START (flag bit 0) also needs a capture format (field 61) with a reference
  index of 12 to 24 bits and at most 18 stop bits. On OK:
  - the run ID is the header's; the sequence and run counters reset;
  - the run's record format is set: 64-bit records (§3.3), or compact
    words (§3.4) when flag bit 0 is set; field 112 reports it;
  - the START response is sent before any DATA frame of the run;
  - the FPGA discards any stale records left in its event FIFO, then
    enables capture;
  - window (word 0): capture stops by itself after this many microseconds,
    0 = until STOP.
- **STOP**: when not streaming, OK at once. While streaming, capture stops
  at once; every record already captured is still sent; the STOP response
  follows the last DATA frame of the run.
- **Window end**: when the window elapses, capture stops; after the last
  DATA frame the FPGA sends an unsolicited RESPONSE with opcode
  RUN_COMPLETE = 0x101, the START's transaction ID and run ID — unless a STOP
  arrived first, in which case the STOP response is sent instead (exactly one
  final response per run).
- While streaming, only STATUS and STOP are accepted (and RESET_USB, §2.4);
  every other command is answered BUSY and does nothing. A second STOP while
  one is pending is answered BUSY (release 5: during a stall it replaces the
  first, §3.5).
- If the FT link is lost, the run ends (no final response). Records left in
  the FIFO are discarded by the next START.

### 3.2 DATA frames

| Word | Content |
|---|---|
| 2 | 0x00010001 (version 1, DATA) |
| 3 | 4096 |
| 4–5 | run ID |
| 6–7 | sequence (0-based, per run) |
| 8–9 | records sent in this run before this frame (compact: non-PAD payload words) |
| 10 | record format: 1 = 64-bit records (§3.3), 2 = compact words (§3.4) |
| 11 | 0 |
| 12 | payload bytes: format 1, 8 × N, N = 1 … 503 records; format 2, always 4028 (1007 words) |
| 13 | 0 |
| 14–15 | FT-clock timestamp when the frame was built |
| 16 … | format 1: N records, each low word then high word, then 0 up to word 1022; format 2: payload words 16–1022 (§3.4) |
| 1023 | CRC |

A frame is built when 503 records (compact: 1007) are waiting, or when
records have waited 1 ms, or at once while the run is ending.

### 3.3 Records (64 bits)

Bit 63 selects the kind.

**Event** (bit 63 = 0): one GPX2 result.

| Bits | Field |
|---|---|
| 62:61 | channel 0–3 (STOP1–STOP4; STOP3 is inverted on purpose at the comparator) |
| 60 | 0 |
| 59:44 | coarse time, low 16 bits (FPGA 100 MHz cycles, 10 ns) |
| 43:20 | reference index (24 bits; zero above the configured width) |
| 19:0 | stop result (20 bits; zero above the configured width) |

**Marker** (bit 63 = 1):

| Bits | Field |
|---|---|
| 62:60 | type: 0 START, 1 TIME, 2 OVERFLOW, 3 END |
| 59:48 | OVERFLOW: events dropped since the previous record, saturating at 4095. END: bit 48 = 1 if the window ended the run, 0 for STOP. Otherwise 0. |
| 47:0 | coarse time, all 48 bits |

- The first record of a run is START; the last is END.
- The coarse time counts lclk_rx cycles: 8 ns in the 250 MHz build (field
  109; release 1: 10 ns).
- A TIME marker is written whenever the low 14 bits of the coarse time wrap
  (every 131.072 µs), so consecutive records are never more than 2^15 cycles
  apart: the host unwraps each event's 16-bit coarse time against the
  previous record (signed difference of the low 16 bits).
- An event that cannot enter the event FIFO within 8 cycles of being
  received (the FIFO is full, or its channel's previous event is still
  waiting) is dropped and counted; as soon as there is space, an OVERFLOW
  marker records the count. Markers wait for space; they are never dropped,
  and they go before waiting events, so the first record after the FIFO has
  been full carries the full coarse time. No record is more than 8 cycles
  older than the record before it.
- The coarse time of an event is taken when its LVDS frame has been
  received, so it trails the stop edge by the GPX2 latency and readout time
  (up to 16 frames when the GPX2 FIFO is full, 0.8 µs for 24-bit frames at
  250 MHz DDR). It serves to unwrap the reference index, not to time events.
  The reference index must wrap slowly enough for that: the host requires
  2^ref_bits REFCLK periods ≥ 4 × (17 frames + 0.5 µs) (6 bits at 250 MHz DDR
  with 18 stop bits; 8 bits at 125 MHz DDR or 250 MHz SDR).
- Time of an event, in units of the GPX2 LSB: reference index ×
  REFCLK_DIVISIONS + stop result, after unwrapping the reference index with
  the coarse time (the host knows the REFCLK frequency; the FPGA does not).

### 3.4 Compact records (release 3, START flag bit 0)

The FPGA captures and orders records exactly as in §3.3 (same FIFO, same
markers, same rules); only the DATA payload differs. Every 32-bit payload
word is one of:

| Word | Bits | Meaning |
|---|---|---|
| **Event** | 31:26 not all ones | 31:14 stop result (18 bits), 13:12 channel 0–3, 11:0 reference index bits 11:0 |
| **EPOCH** | 31:24 = 0xFC | 11:0 reference index bits 23:12 of the events that follow; 23:12 = 0 |
| **HEAD** | 31:24 = 0xFF, not 0xFFFFFFFF | 23:21 marker type (0 START, 1 TIME, 2 OVERFLOW, 3 END), 20:9 info (as bits 59:48 of §3.3), 8:0 = 0 |
| **HI** | 31:24 = 0xFD | 23:0 coarse time bits 47:24 |
| **LO** | 31:24 = 0xFE | 23:0 coarse time bits 23:0 |
| **PAD** | = 0xFFFFFFFF | nothing (fills the frame) |

- An event's reference index is (current epoch << 12) | bits 11:0. The FPGA
  writes an EPOCH word before an event whenever bits 23:12 of its reference
  index differ from the last EPOCH word of the run (always before the run's
  first event), and only then; the EPOCH word and its event are in the same
  frame, the event right after it.
- A marker of §3.3 is three words, HEAD, HI, LO, always together in one
  frame. The rules of §3.3 hold: the first record of a run is START, the
  last END, TIME markers every 2^14 coarse ticks.
- An event carries no coarse time: the host takes the coarse time of the
  last marker (at most one TIME period, 131 µs, earlier than the event's
  capture) and unwraps the 24-bit reference index from it.
- Payload words 16 … 1022 are all used: the records, then PAD words to the
  end (a record that does not fit starts the PAD tail; it goes in the next
  frame). Header word 12 is always 4028; words 8–9 count non-PAD words.
- Compact runs need at most 18 stop bits and a reference index of 12 to 24
  bits (else START answers NOT_READY). An event whose stop result has bits
  17:12 all ones (≥ 258048, impossible with REFCLK_DIVISIONS ≤ 258047, e.g.
  a link error) would read as a marker word: the FPGA drops it and counts it
  in field 111; it is still counted as captured (fields 98–99).

### 3.5 STOP during a link stall (release 5)

A link stall (§4) is a frame waiting while the FT601 holds TXE_N high for
0.5 s or more. Then:

- **Commands are still read**, between frames, even with a response waiting
  or the run's final response due (release 4 read no command then, so the
  FT601's PC-to-FPGA side filled and the host's writes blocked). A command
  read that way that cannot be answered (a response is already waiting) is
  **dropped without a response** and counted in field 120, except STOP and
  RESET_USB. A frame part-way through its burst is never interrupted: no
  command is read until it finishes.
- **A STOP pending while a stall lasts ends the run at once**, whether it
  arrived before or during the stall: capture stops, and the DATA frames not
  yet on the bus, the frame being built and the records in the event FIFO are
  discarded (fields 121, 122, 124). A frame already part-way out finishes
  first. The run's final response is the STOP's (its records and frames
  fields count only what was sent) and is the next frame the host receives.
- **A STOP read while a response waits takes its place**: the waiting
  response is discarded (counted in field 120) and the STOP's response is
  sent instead, with the STOP's transaction ID. A second STOP during a stall
  replaces the first (no BUSY), so the newest STOP is the one answered.

If the FT601 never takes data again, nothing can be answered; RESET_USB
(§2.4) then resets it.

## 4. RESPONSE payload

Valid length 500 bytes: 125 little-endian u32 fields at words 16–140.
Words 141–1022 are zero. (Release 4: 476 bytes, 119 fields; release 3: 452
bytes, 113 fields; release 2: 444 bytes, 111 fields; release 1: 436 bytes,
109 fields.)

| Field | Content |
|---|---|
| 0 | opcode |
| 1 | design version 0x54440006 (release 5: 0x54440005, release 4: 0x54440004, release 3: 0x54440003, release 2: 0x54440002, release 1: 0x54440001) |
| 2 | fault bits: bit 0 FT link lost since FPGA reset; bit 1 a partial command timed out; bit 2 event FIFO read underrun (never expected) |
| 3 | valid command frames since the link came up |
| 4 | discarded command frames since the link came up |
| 5 | Au LED mask |
| 6 | flags: bit 0 board boot done; 1 DAC OK; 2 MCP23S08 OK; 3 U3 OK; 4 U8 OK; 5 AW2013 OK; 6 TMP117 OK; 7 LED mask set |
| 7 | comparator board first error (Comparator_Control format) |
| 8 | board error count |
| 9 | board operation count |
| 10–13 | DAC codes ch1–ch4 (read back) |
| 14–17 | DAC DEVICEID, GAIN, CONFIG, STATUS |
| 18–21 | wipers ch1–ch4 (raw; value in bits 8:0) |
| 22–24 | AW2013 ID, GCR, LCTR |
| 25–27 | AW2013 LCFG0–2 |
| 28–30 | AW2013 PWM0–2 |
| 31–32 | MCP23S08 IODIR, OLAT |
| 33 | DAC code limit, 41953 |
| 34 | TMP117 Device_ID register (expect 0x0117) |
| 35 | TMP117 Temp_Result (16-bit two's complement, 7.8125 m°C per LSB) |
| 36 | TMP117 Configuration register |
| 37 | TMP117 polls: bits 15:0 successful (wrap), bits 31:16 failed (saturate) |
| 38 | GPX2 flags: bit 0 configured; 1 verified; 2 measuring; 3 PARITY pin; 4 parity of readback; 5 INTERRUPT pin (raw, active low); 6 last GPX2 operation failed; 7 test pattern on in the written configuration |
| 39 | GPX2 mismatch mask (bit r = register r differed in the last readback) |
| 40–44 | written configuration, registers 0–16 packed like the CONFIGURE payload |
| 45–49 | last readback, likewise |
| 50–55 | result registers 8–31 from the last GPX_READ_RESULTS, byte (r−8) of the packed bytes |
| 56 | GPX2 operations: bits 15:0 count, bits 31:16 failed |
| 57 | GPX2 last error: bits 7:0 kind (1 readback mismatch, 2 post-INIT readback mismatch, 3 INIT refused), bits 15:8 GPX2 operation (1 CONFIGURE, 2 READ_CONFIG, 3 RESET, 4 INIT, 5 READ_RESULTS) |
| 58 | LVDS: bit 0 LCLKIN enabled; bits 2:1 divider code; bits 6:3 bit phase; bit 8 LVDS MMCM locked; bit 9 IDELAYCTRL ready; bit 10 LVDS controller timeout seen; bits 31:16 phase step |
| 59 | SDO taps (byte c = channel c+1) |
| 60 | FRAME taps |
| 61 | capture format: bits 7:0 reference-index bits; 15:8 stop bits; bit 16 valid; bit 17 DDR |
| 62 | window of the last LINK_TEST (lclk_rx cycles) |
| 63–86 | per channel c, at 63 + 6c: frames, good, bad pattern, structure errors, SDO ones, FRAME ones |
| 87–90 | LCLKOUT histogram: slot 2i in bits 15:0 and slot 2i+1 in bits 31:16 of field 87+i (16-bit, saturating; slot = sample index mod 8) |
| 91 | stream: bit 0 capture requested; bit 1 draining (run ending); bit 2 capture active (LVDS side); bit 3 window ended; bit 4 STOP pending |
| 92 | window µs of the current or last run |
| 93–94 | records sent this run (u64; compact runs: non-PAD payload words) |
| 95–96 | DATA frames sent this run (u64) |
| 97 | events dropped this run (FIFO full; saturating) |
| 98–99 | events captured this run (written to the FIFO; u64) |
| 100 | cycles with structure errors while capturing this run (those frames are not delivered; saturating) |
| 101 | event FIFO highest fill this run (records) |
| 102–103 | TXE stall cycles this run (u64; FT cycles: 15 ns, release 6 20 ns) |
| 104–105 | FT cycles this run with RXF_N low while the FPGA held the bus to transmit (u64) |
| 106–107 | run ID of the current or last run |
| 108 | LCLKIN at divider code 0, kHz (250000) |
| 109 | lclk_rx period = coarse tick = LINK_TEST cycle, ps (8000) |
| 110 | bits 15:0 LVDS_PHASE steps (224); bits 23:16 samples per lclk_rx cycle (4) |
| 111 | events of the current or last run dropped by the compact packer (stop result in the marker space, §3.4; saturating) |
| 112 | record format of the current or last run: 1 (64-bit) or 2 (compact); 1 after reset |
| 113 | link stalls since the FPGA was configured (saturating; see below) |
| 114 | last stall: bit 0 it ended with the link up (0: it lasted until the link went down, RESET_USB or the reset button); bit 1 the FPGA was in a transmit burst (holding the bus, WR_N low); bit 2 the frame was a RESPONSE (0: DATA); bit 3 a run was active; bit 4 a STOP was pending; bit 5 RXF_N was low when the stall was detected; bit 6 RXF_N was low at some time during the stall; bits 25:16 words of the frame the FT601 had accepted (bursts; 0 otherwise) |
| 115–116 | last stall: length in FT cycles (u64, at most 40 bits; 15 ns each, release 6 20 ns) |
| 117 | last stall: DATA frames of the run sent before it (low 32 bits) |
| 118 | longest wait for TXE_N with a frame to send that ended without becoming a stall, since the FPGA was configured, FT cycles (release 5; release 4: every wait, the current one included, saturating at 2^32 − 1) |
| 119 | field 118 when the last stall began: the longest earlier wait (release 5) |
| 120 | commands dropped or responses discarded during stalls (§3.5) since the link came up (saturating) |
| 121 | event-FIFO records discarded by a STOP during a stall, current or last run (saturating) |
| 122 | DATA frames discarded by a STOP during a stall, current or last run (saturating) |
| 123 | RESET_USB requests accepted since the FPGA was configured (saturating; no reset) |
| 124 | bit 0: the current or last run was ended by a STOP during a stall (§3.5) |

**Link stalls (fields 113–119, releases 4–6).** A stall is a frame waiting to
be sent (part-way through its burst, or ready in a slot) while TXE_N stays
high, for at least 0.5 s (33 333 333 FT cycles; release 6: 25 000 000). Release 5: a stall lasts
until TXE_N goes low again (a frame discarded by a STOP does not end it);
field 118 records the longest wait that ended before reaching 0.5 s, and field
119 its value when the last stall began, so a stall that followed ever longer
waits shows them. Fields 113–119 and 123 have no reset: the link going down
(the Ft+ unplugged, its clock lost, RESET_USB) and the reset button leave
them as they were, so a host that reconnects after a stall reads its
description; only reconfiguring the FPGA (power cycle, loading an image)
clears them. They are copied when the response starts (release 5; release 4
read them directly). A response generated before a stall began (one that
then waited) shows the record before it.

Fields 56–107 that come from the LVDS side (58 bits 8–10, 62–90, 91 bits
2–3, 97–101) are a snapshot taken during the command; the others are exact
at the response.

## 5. LEDs

While a link stall lasts (§4, release 4) the LEDs show the **stall display**,
over the host pattern and the status: LED7 blinks opposite LED0 (the
heartbeat); LED1 on (link up); LED2 the FPGA is in a transmit burst; LED3 the
waiting frame is a RESPONSE (off: DATA); LED4 LCLKIN enabled; LED5 streaming;
LED6 RXF_N low (the host has sent data the FPGA has not read). It ends when
TXE_N goes low again, the link goes down (also during RESET_USB) or the reset
button is pressed.

Otherwise, once SET_LEDS has been accepted and the link is up, the LEDs show
the host pattern. Otherwise: LED0 heartbeat; LED1 FT link up; LED2 board boot
done; LED3 GPX2 verified; LED4 LCLKIN enabled; LED5 streaming; LED6 TMP117
OK; LED7 FT link lost, a board error or a failed GPX2 operation since reset,
or (release 4) a link stall since the link came up.
