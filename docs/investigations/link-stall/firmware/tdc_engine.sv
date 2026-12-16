// TDC firmware FT601 engine (PROTOCOL.md), FT capture-clock domain.
//
// Derived from two engines that run on hardware:
//   - Comparator_Control release 1 (cc_engine.sv): command receive and
//     checks, the four-phase handshake to the Au-domain controller, response
//     generation after the acknowledge from a copy of the controller's
//     results;
//   - Test_project release 10 (ft601_fast_66mhz.sv at parent commit
//     814fc87): the DATA path (two DATA slots and one RESPONSE slot in one
//     block RAM, a word-per-cycle generator with the word-wise CRC), the
//     TXE_N gate and the 16-cycle minimum gap after every DATA frame (STOP
//     under back-pressure).
// Unchanged from both: the bus ownership / turnaround scheme (Test_project
// docs/turnaround-review.md R1-R5: one ownership register in pin polarity
// {fpga_released, ft_oe_idle}, every grant through own_interlock() after
// IDLE_CYCLES NONE cycles, RD_N only after OE_N has been low for a cycle,
// WR_N only after the FPGA has driven the bus for a cycle, every
// FT601-facing pin an IOB register preset by async_safe).
//
// Changed: DATA payloads are event records read from the event FIFO (XPM
// async FIFO, first-word-fall-through, written by lvds_rx) instead of
// generated patterns; no pacing (a frame is built when 503 records wait,
// when records have waited FLUSH_CYCLES, or at once while a run ends);
// generated frames are never discarded (STOP drains them); the final response
// of a run (STOP or RUN_COMPLETE) follows the last DATA frame and is built
// after a final handshake, so its LVDS-side counters are current.
//
// Release 3: compact runs (START flag bit 0, PROTOCOL.md 3.4).  The event
// FIFO and everything before it are unchanged; only this generator differs:
// each 64-bit record becomes 32-bit payload words (an event one word, plus an
// EPOCH word when bits 23:12 of its reference index change; a marker three
// words), the frame payload is always 1007 words with PAD words after the
// last record, and an event whose stop result would read as a marker word is
// dropped and counted (response field 111).
//
// Release 4: a link-stall indicator (PROTOCOL.md 4, fields 113-118, and 5).
// It only observes: no bus, ownership or frame behaviour changes.  A stall is
// a frame waiting to be sent (in a burst, or ready in a slot) while TXE_N
// stays high; one that lasts STALL_DETECT_CYCLES is counted and recorded
// (where the frame stood, RXF_N, its length).  The record has no reset and
// changes only while async_safe is low, so it survives the link going down
// (unplugging the Ft+ stops the FT clock) and the reset button, and is read
// with STATUS afterwards; only reconfiguration clears it.  While a stall
// lasts, stall_now drives the stall LED display in top_tdc.
//
// Release 5: STOP always gets through a stall, and the host can reset the
// FT601 (PROTOCOL.md 2.4, 3.5, 4 fields 118-124).  Under normal operation the bus
// behaviour is release 4's; the differences are limited to a stall:
//  - while a stall lasts (stall_now) the engine reads command frames between
//    frames even with a response waiting or the run's final response due
//    (rx_stalled), so the FT601's PC-to-FPGA side never fills; a command read
//    that way that cannot be answered is dropped and counted (field 120);
//  - a STOP pending while a stall lasts ends the run at once (run_abort):
//    the DATA slots not on the bus, the frame being generated and the event
//    FIFO are discarded and counted (fields 121, 122, 124), so the STOP's
//    response is the next frame; a STOP read during a stall replaces a
//    response still waiting (counted in field 120);
//  - a stall ends only when TXE_N goes low again (not when its frame is
//    discarded), and the longest wait (field 118) now counts only waits that
//    ended without becoming a stall; field 119 keeps its value when the last
//    stall began;
//  - RESET_USB (0x50) toggles usb_reset_toggle: top_tdc then releases the
//    bus, pulses FT_RESET_N from the Au clock and waits for the FT601 to come
//    back.  It has no response.  Field 123 counts the requests (no reset).
// The response's link-stall fields are now copied when the response starts
// (release 4 read them directly; a stall could begin while a response was
// generated with a DATA slot ready).
//
// Release 6: release 5 with the FT601 bus at 50 MHz instead of 66.67 MHz (a
// timing experiment on the link stall; the FT601 must be configured for a
// 50 MHz FIFO clock).  This engine is unchanged except its design version
// and the defaults of the cycle counts that stand for times (10 ms, 1 ms,
// 0.5 s), now in 20 ns FT cycles; every FT-cycle count it reports
// (fields 102-105, 115-119) is in 20 ns cycles.
//
// The FPGA drives DATA/BE only to send a RESPONSE or the DATA of a run, and
// both exist only after a CRC-valid COMMAND frame.
module tdc_engine #(
    parameter integer IDLE_CYCLES       = 3,
    parameter integer MIN_GAP_CYCLES    = 16,
    parameter integer LONG_GAP_CYCLES   = 128,      // after every LONG_GAP_EVERY-th DATA frame
    parameter integer LONG_GAP_EVERY    = 8,        // power of two
    parameter integer RX_TIMEOUT_CYCLES = 500_000,  // 10 ms at 50 MHz: discard a partial command
    parameter integer FLUSH_CYCLES      = 50_000,   // 1 ms: send a partly filled DATA frame
    parameter integer GUARD_CYCLES      = 32,       // FIFO flag settling after capture stops
    parameter integer ARM_TIMEOUT       = 50_000,   // 1 ms for lvds_rx to start a run
    parameter integer STALL_LIMIT       = 4095,     // generator waits for a record this long at most
    parameter integer DAC_CODE_MAX      = 41953,
    parameter integer FIFO_COUNT_W      = 14,
    parameter integer LCLK_MAX_KHZ      = 250_000,  // F: LCLKIN at divider code 0 (response field 108)
    parameter integer COARSE_PS         = 8_000,    // lclk_rx period = coarse-time tick (field 109)
    parameter integer PHASE_STEPS       = 224,      // fine-phase steps per sampling-clock period (field 110)
    parameter integer STALL_DETECT_CYCLES = 25_000_000,  // 0.5 s of TXE_N high with a frame waiting: a stall
    parameter logic [31:0] DESIGN_VERSION = 32'h5444_0006
) (
    input  logic          ft_capture_clk,
    input  logic          ft_launch_clk,
    input  logic          async_safe,
    input  logic          clock_lost,      // Au domain, sticky; synchronized here
    input  logic          ft_txe_n,
    input  logic          ft_rxf_n,
    input  logic [31:0]   ft_data_i,
    input  logic [3:0]    ft_be_i,
    output logic          ft_wr_n,
    output logic          ft_rd_n,
    output logic          ft_oe_n,
    output logic [31:0]   ft_data_o,
    output logic [3:0]    ft_be_o,
    output logic [31:0]   ft_data_t,
    output logic [3:0]    ft_be_t,
    output logic [7:0]    led_user,
    output logic          led_valid,
    output logic          command_seen,
    output logic          streaming,
    // Link-stall indicator (release 4), for the LEDs (synchronized in top_tdc)
    output logic          stall_now,       // a stall is in progress
    output logic          stall_seen,      // a stall since the link came up
    output logic          stall_mid,       // the stalled frame is part sent (last stall)
    output logic          stall_resp,      // the stalled frame is a RESPONSE (last stall)
    output logic          rxf_now,         // registered !RXF_N: the host has data waiting
    // FT601 reset request (release 5): toggles once per accepted RESET_USB;
    // no reset, so a toggle survives the FT clock stopping (top_tdc, Au domain)
    output logic          usb_reset_toggle,
    // sys_ctrl handshake (Au domain)
    output logic          hs_req,
    output logic [4:0]    hs_op,
    output logic [3:0]    hs_mask,
    output logic [255:0]  hs_args,
    input  logic          hs_ack,
    input  logic          hs_idle,
    input  logic [3263:0] sys_res,         // stable while acknowledged
    // Event FIFO read side (this clock)
    input  logic [63:0]   fifo_dout,
    input  logic          fifo_empty,
    input  logic [FIFO_COUNT_W-1:0] fifo_rd_count,
    output logic          fifo_rd_en,
    // lvds_rx run control
    output logic          stream_en,
    output logic [31:0]   run_window,
    input  logic          capture_active,  // lvds_rx domain
    input  logic          window_done      // lvds_rx domain
);
    localparam integer FRAME_WORDS = 1024;
    localparam logic [31:0] MAGIC0 = 32'h46325541;  // "AU2F"
    localparam logic [31:0] MAGIC1 = 32'h31303654;  // "T601"
    localparam logic [31:0] OP_START = 32'd1, OP_STOP = 32'd2, OP_STATUS = 32'd3,
                            OP_SET_LEDS = 32'd6, OP_THRESH = 32'h20, OP_HYST = 32'h21,
                            OP_LED1 = 32'h22, OP_LED2 = 32'h23, OP_PROBE = 32'h24,
                            OP_READBACK = 32'h25, OP_GPX_CONFIGURE = 32'h30,
                            OP_GPX_READ_CONFIG = 32'h31, OP_GPX_RESET = 32'h32,
                            OP_GPX_INIT = 32'h33, OP_GPX_READ_RESULTS = 32'h34,
                            OP_LVDS_SET = 32'h40, OP_LVDS_PHASE = 32'h41,
                            OP_LINK_TEST = 32'h42, OP_USB_RESET = 32'h50,
                            OP_RUN_COMPLETE = 32'h0000_0101;
    localparam logic [31:0] USB_RESET_MAGIC = 32'h5553_4252;  // RESET_USB argument 0
    localparam logic [31:0] ST_OK = 32'd0, ST_BAD_COMMAND = 32'd1, ST_BAD_ARGUMENT = 32'd2,
                            ST_BUSY = 32'd3, ST_DEVICE_ERROR = 32'd5, ST_NOT_READY = 32'd6;
    localparam logic [31:0] RESP_BYTES  = 32'd500;      // 125 u32 fields
    localparam logic [9:0]  MAX_RECORDS = 10'd503;      // 64-bit records per DATA frame
    localparam logic [9:0]  MAX_WORDS   = 10'd1007;     // compact payload words per DATA frame
    localparam logic [31:0] PAD_WORD    = 32'hFFFF_FFFF;
    localparam logic [31:0] COMPACT_PAYLOAD_BYTES = 32'd4028;
    localparam logic [4:0]  SOP_NONE = 5'd0, SOP_THRESH = 5'd1, SOP_HYST = 5'd2, SOP_LED1 = 5'd3,
                            SOP_LED2 = 5'd4, SOP_PROBE = 5'd5, SOP_READBACK = 5'd6,
                            SOP_GPX_CONFIGURE = 5'd8, SOP_GPX_READ_CONFIG = 5'd9,
                            SOP_GPX_RESET = 5'd10, SOP_GPX_INIT = 5'd11,
                            SOP_GPX_READ_RESULTS = 5'd12, SOP_LVDS_SET = 5'd16,
                            SOP_LVDS_PHASE = 5'd17, SOP_LINK_TEST = 5'd18;
    localparam logic [31:0] CODE_MAX = 32'(DAC_CODE_MAX);

    typedef enum logic [3:0] {
        S_IDLE, S_RX_ENABLE, S_RX_BURST, S_CMD_CHECK, S_CMD_EXEC, S_TX_SETUP, S_TX_BURST, S_TX_DONE
    } state_t;
    typedef enum logic [1:0] {OWN_NONE, OWN_FPGA, OWN_FT601} owner_t;
    typedef enum logic [1:0] {G_IDLE, G_WORD, G_FLUSH, G_CRC} gen_state_t;
    typedef enum logic [2:0] {H_IDLE, H_SETTLE, H_WAIT_IDLE, H_REQ, H_RESULT, H_RELEASE} hs_state_t;
    typedef enum logic [2:0] {ST_IDLE, ST_PURGE, ST_ARM, ST_RUN, ST_DRAIN, ST_FINAL} sstate_t;

    state_t state;
    state_t state_next;

    // ---------------------------------------------------------------------
    // Ownership (release-6 rules)
    // ---------------------------------------------------------------------
    (* MAX_FANOUT = 8 *) logic fpga_released;
    logic ft_oe_idle;
    logic rd_idle;
    logic wr_idle;
    logic [1:0] none_count;
    owner_t owner;
    owner_t own_request;
    owner_t own_granted;
    logic rd_request;
    logic wr_request;

    initial begin
        if (IDLE_CYCLES < 2 || IDLE_CYCLES > 4)
            $error("IDLE_CYCLES must be 2..4 (turnaround review R3; none_count saturates at 3)");
        if (RX_TIMEOUT_CYCLES < 64 || RX_TIMEOUT_CYCLES > 1048575)
            $error("RX_TIMEOUT_CYCLES must be 64..2^20-1");
        if (MIN_GAP_CYCLES < 0 || MIN_GAP_CYCLES > 255)
            $error("MIN_GAP_CYCLES must be 0..255");
        if (FIFO_COUNT_W < 11)
            $error("FIFO_COUNT_W must be >= 11 (EVENT_FIFO_DEPTH >= 1024): a compact frame starts at 1007 records");
        if (LONG_GAP_CYCLES < MIN_GAP_CYCLES || LONG_GAP_CYCLES > 255)
            $error("LONG_GAP_CYCLES must be MIN_GAP_CYCLES..255");
        if (LONG_GAP_EVERY < 1 || LONG_GAP_EVERY > 64 || (LONG_GAP_EVERY & (LONG_GAP_EVERY - 1)) != 0)
            $error("LONG_GAP_EVERY must be a power of two, 1..64");
        if (FLUSH_CYCLES < 1 || FLUSH_CYCLES > 16777215 || ARM_TIMEOUT < 1 || ARM_TIMEOUT > 16777215)
            $error("FLUSH_CYCLES and ARM_TIMEOUT must be 1..2^24-1");
        if (GUARD_CYCLES < 8 || GUARD_CYCLES > 255)
            $error("GUARD_CYCLES must be 8..255");
        if (DAC_CODE_MAX < 1 || DAC_CODE_MAX > 65535)
            $error("DAC_CODE_MAX must be 1..65535");
        if (STALL_DETECT_CYCLES < 1000 || STALL_DETECT_CYCLES > 2_000_000_000)
            $error("STALL_DETECT_CYCLES must be 1000..2e9");
    end

    function automatic owner_t own_interlock(input owner_t current, input owner_t request,
                                             input logic [1:0] idle_count);
        if (request == OWN_NONE || request == current)
            return request;
        if (current == OWN_NONE && idle_count >= IDLE_CYCLES - 1)
            return request;
        return OWN_NONE;
    endfunction

    function automatic logic [31:0] crc_byte(input logic [31:0] prior, input logic [7:0] value);
        logic [31:0] c;
        c = prior ^ {24'd0, value};
        for (int i = 0; i < 8; i++)
            c = (c >> 1) ^ ((c[0]) ? 32'hedb88320 : 32'd0);
        return c;
    endfunction

    function automatic logic [31:0] crc_word(input logic [31:0] prior, input logic [31:0] value);
        logic [31:0] c;
        c = prior;
        for (int b = 0; b < 4; b++)
            c = crc_byte(c, value[8*b +: 8]);
        return c;
    endfunction

    assign owner = !ft_oe_idle ? OWN_FT601 : (!fpga_released ? OWN_FPGA : OWN_NONE);

    // ---------------------------------------------------------------------
    // Receive side
    // ---------------------------------------------------------------------
    (* IOB = "FALSE" *) logic [31:0] data_in_q;
    (* IOB = "FALSE" *) logic [3:0]  be_in_q;
    logic        rxf_q;           // registered !RXF_N, used only to request the bus
    logic        txe_q;           // registered !TXE_N, used only to request the bus
    logic [10:0] rx_count;
    logic        rx_accept_q;
    logic [9:0]  rx_index_q;
    logic [19:0] rx_idle_count;
    logic        accepted_read;
    logic        accepted_write;

    logic [31:0] rx_crc;
    logic        rx_crc_ok;
    logic        rx_hdr_bad;
    logic        rx_be_bad;
    logic [9:0]  rx_nz_end;       // 1 + payload index of the last nonzero payload word (0: none)
    logic [63:0] rx_run;
    logic [63:0] rx_txn;
    logic [31:0] rx_opcode;
    logic [31:0] rx_len;
    logic [31:0] rx_arg [0:7];

    // ---------------------------------------------------------------------
    // Command, handshake, run and response state
    // ---------------------------------------------------------------------
    logic [7:0]  led_mask;
    logic [31:0] cmd_ok_count;
    logic [31:0] cmd_bad_count;
    logic        rx_timeout_seen;
    logic        underrun_seen;
    (* ASYNC_REG = "TRUE" *) logic [1:0] clock_lost_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] hs_ack_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] hs_idle_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] cap_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] wdone_sync;

    hs_state_t   hs_state;
    logic [1:0]  hs_settle;
    logic        hs_capture;
    logic        hs_sys_op;       // the pending command runs a controller operation
    logic        hs_final;        // the pending handshake precedes a run's final response

    logic        resp_req;
    logic [31:0] resp_opcode;
    logic [31:0] resp_status;
    logic [63:0] resp_run;
    logic [63:0] resp_txn;
    logic        resp_generating;
    logic        resp_ready;
    logic        resp_outstanding;

    sstate_t     sstate;
    logic        stop_pending;
    logic [63:0] stop_txn;
    logic [63:0] stop_run;
    logic [63:0] run_id;
    logic [63:0] start_txn;
    logic [31:0] start_window;    // window of the START being acknowledged
    logic        start_compact;   // flag bit 0 of the START being acknowledged
    logic        run_compact;     // the current or last run uses compact records
    logic [31:0] compact_invalid; // events dropped by the compact packer this run (saturating)
    logic [7:0]  guard_count;
    logic [23:0] arm_count;
    logic [23:0] flush_count;
    logic        flush_expired;
    logic        drained;
    logic        final_wait;

    // Response snapshot (FT-local part), captured when generation starts.
    logic [31:0] snap_opcode;
    logic [31:0] snap_status;
    logic [63:0] snap_run;
    logic [63:0] snap_txn;
    logic [63:0] snap_timestamp;
    logic [31:0] snap_ok;
    logic [31:0] snap_bad;
    logic [2:0]  snap_fault;
    logic [7:0]  snap_led;
    logic        snap_led_valid;
    logic        snap_capreq;
    logic        snap_draining;
    logic        snap_stop_pending;
    logic [31:0] snap_window;
    logic [63:0] snap_records;
    logic [63:0] snap_frames;
    logic [63:0] snap_stall;
    logic [63:0] snap_rxf_tx;
    logic [63:0] snap_cur_run;
    logic [31:0] snap_compact_invalid;
    logic        snap_compact;
    // Controller result words, copied at the handshake acknowledge.
    logic [31:0] brd_w [0:101];

    // ---------------------------------------------------------------------
    // Generator and transmit (release-10 slot scheme)
    // ---------------------------------------------------------------------
    (* ram_style = "block" *) logic [31:0] frames [0:4095];
    gen_state_t  gen_state;
    logic        gen_is_resp;
    logic [1:0]  ready;           // DATA slots 0/1
    logic [9:0]  slot_nrec [0:1];  // records (64-bit) or payload words (compact) per slot
    logic [9:0]  gen_nrec;         // records committed to this frame
    logic        gen_zero_fill;   // the FIFO failed to deliver: rest of the records are zero
    logic [11:0] gen_stall;
    logic [63:0] generated_frames;
    logic [63:0] records_generated;
    logic [63:0] sent_frames;
    logic [63:0] records_sent;
    logic [63:0] ft_cycles;
    logic [63:0] frame_timestamp;
    logic [31:0] crc_state;
    logic [10:0] gen_word;
    logic [31:0] gen_value;
    logic [31:0] gen_value_q;
    logic [9:0]  gen_addr_q;
    logic        gen_pipe_valid;
    logic [31:0] data_value;
    logic [31:0] resp_value;
    logic        gen_write;
    logic [11:0] gen_write_addr;
    logic [31:0] gen_write_data;
    logic        gen_record_word; // this generator word is a record word
    logic        gen_stall_now;   // ... and its record has not arrived
    logic        gen_pop;
    logic        data_gen_allowed;
    logic        data_tx_busy;
    // Compact generator (run_compact)
    logic        gen_padding;     // the rest of this frame's payload is PAD
    logic [9:0]  gen_taken;       // records taken from the FIFO for this frame
    logic [9:0]  gen_dwords;      // non-PAD payload words written to this frame
    logic [1:0]  cm_phase;        // word of the current marker: HEAD, HI, LO
    logic [11:0] epoch_q;         // reference index bits 23:12 of the last EPOCH word
    logic        epoch_valid;
    logic        c_payload;       // this generator word is a compact payload word
    logic        c_have;          // a committed record is still to be taken
    logic        c_marker;
    logic        c_invalid;       // an event whose word would read as a marker
    logic [11:0] c_epoch;
    logic        c_need_epoch;
    logic [10:0] c_room;          // payload words left, this one included
    logic        c_fits;          // the record's remaining words fit this frame
    logic        c_take;          // the record is taken from the FIFO this cycle
    logic        c_skip;          // ... without a word (invalid event)
    logic [31:0] c_word;

    logic        tx_is_resp;
    logic [1:0]  tx_slot;
    logic [1:0]  tx_slot_sel;
    logic        tx_start;
    logic [10:0] tx_count;
    logic [9:0]  tx_read_addr;
    logic        tx_read;
    logic [11:0] tx_read_address;
    logic [31:0] tx_word;
    // KEEP: a fabric register between the frame-store RAM and the pin
    // registers (release 7); without it synthesis folds it into the RAM's
    // output register and the half-cycle path to the pins starts at the RAM.
    (* keep = "true" *) logic [31:0] launch_word;
    logic [63:0] stall_cycles;
    logic [63:0] rxf_tx_cycles;
    logic [7:0]  gap_count;
    logic        gap_ok;
    logic        long_gap;        // the gap after the last DATA frame is LONG_GAP_CYCLES
    logic        tx_want;
    logic        txe_wait;
    logic        data_tx_ready;
    logic        tx_candidate;
    logic        rx_candidate;

    // Link-stall indicator (release 4).  wait_cycles and the live flags reset
    // with async_safe; the rec_* record does not (initial values only).
    logic        tx_pending;      // a frame is on the bus or ready to send
    logic        tx_blocked;      // ... and TXE_N was high
    logic        stall_begins;    // this cycle makes the wait a stall
    logic [39:0] wait_cycles;     // consecutive blocked cycles (saturating)
    logic [31:0] rec_count    = 32'd0;  // stalls since configuration (saturating)
    logic        rec_ended    = 1'b0;   // the last stall ended with the link up
    logic        rec_mid      = 1'b0;   // ... began part-way through a frame
    logic        rec_resp     = 1'b0;   // ... the frame was a RESPONSE
    logic        rec_run      = 1'b0;   // ... a run was active
    logic        rec_stop     = 1'b0;   // ... a STOP was pending
    logic        rec_rxf_at   = 1'b0;   // ... RXF_N was low when it was detected
    logic        rec_rxf_seen = 1'b0;   // ... RXF_N was low at some time during it
    logic [9:0]  rec_words    = 10'd0;  // ... words of the frame already accepted
    logic [39:0] rec_cycles   = 40'd0;  // ... its length in FT cycles
    logic [31:0] rec_frames   = 32'd0;  // ... DATA frames of the run sent before it
    logic [31:0] rec_max_wait = 32'd0;  // longest wait that ended without becoming a stall
    logic [31:0] rec_pre_wait = 32'd0;  // rec_max_wait when the last stall began
    logic [31:0] usb_reset_count = 32'd0;  // RESET_USB requests since configuration (saturating)
    logic        usb_toggle = 1'b0;
    // Release 5: commands during a stall, and runs ended by a STOP in a stall.
    logic        rx_normal;       // a command can be read and answered as in release 4
    logic        rx_stalled;      // a command can be read because a stall lasts
    logic        rx_via_stall;    // the command being read was granted through rx_stalled
    logic        cmd_blocked;     // the command in S_CMD_EXEC cannot be answered
    logic        exec_usb_reset;  // the command is a valid RESET_USB
    logic        run_abort;       // the run is being ended at once (STOP during a stall)
    logic        run_aborted;     // the current or last run was ended that way
    logic        abort_pop;       // a FIFO record is discarded by the abort this cycle
    logic        data_on_bus;     // a DATA frame is on the bus or granted it this cycle
    logic [1:0]  abort_drop;      // DATA slot i is discarded by the abort this cycle
    logic [1:0]  abort_frame_inc; // frames discarded by the abort this cycle
    logic [31:0] unanswered;      // commands dropped / responses discarded in stalls (saturating)
    logic [31:0] abort_records;   // FIFO records discarded by the abort (this run, saturating)
    logic [31:0] abort_frames;    // DATA frames discarded by the abort (this run, saturating)
    // Response copies of the link-stall fields (release 5).
    logic [31:0] snap_rec_count, snap_rec_flags, snap_rec_frames, snap_rec_max_wait,
                 snap_rec_pre_wait, snap_unanswered, snap_abort_records, snap_abort_frames,
                 snap_usb_resets;
    logic [39:0] snap_rec_cycles;
    logic        snap_aborted;

    logic        frame_ok;
    logic        streaming_now;
    logic [31:0] exec_status;
    logic        exec_leds;
    logic        exec_defer_stop;  // a STOP while streaming: answered when the run ends
    logic [4:0]  exec_sop;
    logic [3:0]  exec_mask;
    logic [255:0] exec_args;

    assign streaming_now    = sstate != ST_IDLE;
    assign resp_outstanding = (hs_state != H_IDLE) || resp_req || resp_generating || resp_ready;
    assign data_tx_ready    = ready[sent_frames[0]] && !resp_generating && !resp_ready;
    assign gap_ok           = gap_count >= (long_gap ? 8'(LONG_GAP_CYCLES) : 8'(MIN_GAP_CYCLES));
    assign tx_want          = resp_ready || (data_tx_ready && gap_ok && rx_count == 11'd0);
    assign tx_candidate     = tx_want && txe_q;
    assign txe_wait         = (state == S_IDLE) && tx_want && !txe_q && !rx_candidate;
    // One response slot: accept a new command only when none is pending,
    // and not while a run's final response is due (a partly received
    // command may finish).
    assign rx_normal        = !resp_outstanding && (!final_wait || rx_count != 11'd0);
    // Release 5: during a stall, also with a response waiting or the final
    // response due (but not while a handshake or a response is being made).
    assign rx_stalled       = stall_now && hs_state == H_IDLE && !resp_req && !resp_generating;
    assign rx_candidate     = rxf_q && (rx_normal || rx_stalled);
    assign cmd_blocked      = resp_outstanding || (rx_via_stall && final_wait);

    // A stall: a frame waits (part sent, or ready in a slot) and TXE_N stays
    // high.  Registered terms only; nothing here feeds the bus logic.
    assign tx_pending   = state == S_TX_BURST || resp_ready || ready != 2'b00;
    // A stall ends only when TXE_N goes low (not when its frame is discarded).
    assign tx_blocked   = (tx_pending || stall_now) && !txe_q;
    assign stall_begins = tx_blocked && wait_cycles == 40'(STALL_DETECT_CYCLES - 1);
    assign stall_mid    = rec_mid;
    assign stall_resp   = rec_resp;
    assign rxf_now      = rxf_q;

    assign accepted_read  = (state == S_RX_BURST) && !rd_idle && !ft_rxf_n;
    // wr_idle is always low in S_TX_BURST (asserted below).  It is left out
    // so that no asynchronously preset register reaches the block-RAM read
    // enable or address (DRC REQP-1839), as in release 7.
    assign accepted_write = (state == S_TX_BURST) && !ft_txe_n;

    always_comb begin
        state_next  = state;
        own_request = OWN_NONE;
        rd_request  = 1'b0;
        wr_request  = 1'b0;
        case (state)
            S_IDLE: begin
                if (rx_candidate)
                    own_request = OWN_FT601;
                else if (tx_candidate)
                    own_request = OWN_FPGA;
            end
            S_RX_ENABLE: begin
                own_request = OWN_FT601;
                rd_request  = 1'b1;
                state_next  = S_RX_BURST;
            end
            S_RX_BURST: begin
                if (accepted_read && rx_count == FRAME_WORDS - 1) begin
                    state_next = S_CMD_CHECK;
                end else if (!ft_rxf_n) begin
                    own_request = OWN_FT601;
                    rd_request  = 1'b1;
                end else begin
                    state_next = S_IDLE;
                end
            end
            S_CMD_CHECK: state_next = S_CMD_EXEC;
            S_CMD_EXEC:  state_next = S_IDLE;
            S_TX_SETUP: begin
                own_request = OWN_FPGA;
                wr_request  = 1'b1;
                state_next  = S_TX_BURST;
            end
            S_TX_BURST: begin
                if (accepted_write && tx_count == FRAME_WORDS - 1) begin
                    state_next = S_TX_DONE;
                end else begin
                    own_request = OWN_FPGA;
                    wr_request  = 1'b1;
                end
            end
            S_TX_DONE: state_next = S_IDLE;
            default:   state_next = S_IDLE;
        endcase

        own_granted = own_interlock(owner, own_request, none_count);
        if (state == S_IDLE && own_granted == OWN_FT601)
            state_next = S_RX_ENABLE;
        if (state == S_IDLE && own_granted == OWN_FPGA)
            state_next = S_TX_SETUP;
    end

    assign tx_start    = (state == S_IDLE) && (own_granted == OWN_FPGA);
    assign tx_slot_sel = resp_ready ? 2'd2 : {1'b0, sent_frames[0]};

    // Ownership, strobe and gap registers: asynchronous preset (R5).
    always_ff @(posedge ft_capture_clk or posedge async_safe) begin
        if (async_safe) begin
            fpga_released <= 1'b1;
            ft_oe_idle    <= 1'b1;
            rd_idle       <= 1'b1;
            wr_idle       <= 1'b1;
            none_count    <= 2'd0;
        end else begin
            fpga_released <= own_granted != OWN_FPGA;
            ft_oe_idle    <= own_granted != OWN_FT601;
            rd_idle <= !(rd_request && own_granted == OWN_FT601 && !ft_oe_idle);
            wr_idle <= !(wr_request && own_granted == OWN_FPGA && !fpga_released);
            if (owner == OWN_NONE && own_granted == OWN_NONE)
                none_count <= none_count == 2'd3 ? 2'd3 : none_count + 2'd1;
            else
                none_count <= 2'd0;
        end
    end

    // Fabric capture of the FT601-driven bus (release 6) and synchronizers.
    always_ff @(posedge ft_capture_clk) begin
        data_in_q <= ft_data_i;
        be_in_q   <= ft_be_i;
        clock_lost_sync <= {clock_lost_sync[0], clock_lost};
        hs_ack_sync     <= {hs_ack_sync[0], hs_ack};
        hs_idle_sync    <= {hs_idle_sync[0], hs_idle};
        cap_sync        <= {cap_sync[0], capture_active};
        wdone_sync      <= {wdone_sync[0], window_done};
    end

    // ---------------------------------------------------------------------
    // Command decision (combinational, used in S_CMD_EXEC)
    // ---------------------------------------------------------------------
    // Payload words at or after the valid length must be zero.
    function automatic logic pad_ok(input logic [9:0] nz_end, input logic [9:0] words);
        return nz_end <= words;
    endfunction

    function automatic logic chan_args_ok(input logic [31:0] mask_word, input logic [31:0] a0,
                                          input logic [31:0] a1, input logic [31:0] a2,
                                          input logic [31:0] a3, input logic [31:0] limit);
        logic ok;
        logic [31:0] a [0:3];
        a[0] = a0; a[1] = a1; a[2] = a2; a[3] = a3;
        ok = mask_word[31:4] == 28'd0 && mask_word[3:0] != 4'd0;
        for (int ch = 0; ch < 4; ch++)
            if (mask_word[ch] ? (a[ch] > limit) : (a[ch] != 32'd0))
                ok = 1'b0;
        return ok;
    endfunction

    // GPX2 configuration: board rules and fixed bits (PROTOCOL.md 2.1).
    function automatic logic gpx_cfg_ok(input logic [31:0] w0, input logic [31:0] w1,
                                        input logic [31:0] w2, input logic [31:0] w3,
                                        input logic [31:0] w4);
        logic        ok;
        logic [7:0]  r0, r1, r2, r5, r6, r7;
        logic [19:0] divisions;
        logic [20:0] div_limit;
        r0 = w0[7:0];   r1 = w0[15:8];  r2 = w0[23:16];
        r5 = w1[15:8];  r6 = w1[23:16]; r7 = w1[31:24];
        divisions = {w1[11:8], w1[7:0], w0[31:24]};
        div_limit = (21'd1 << (5'd14 + {2'd0, r2[4:3], 1'b0})) - 21'd1;
        ok = r0[4]                          // PIN_ENA_REFCLK
          && r1[7:6] != 2'b11               // HIGH_RESOLUTION defined
          && r1[5:4] != 2'b11               // CHANNEL_COMBINE defined
          && r5[7:4] == 4'b0000             // fixed
          && r6[7:5] == 3'b110              // fixed
          && r6[3:0] == 4'b0000             // fixed
          && !r7[7]                         // REFCLK_BY_XOSC = 0
          && r7[6]                          // fixed
          && r7[3:0] == 4'b0011             // fixed
          && w2 == 32'h0A0013A1             // registers 8-11, fixed
          && w3 == 32'h7DF1CCCC             // registers 12-15, fixed
          && w4 == 32'h0000_0000            // register 16 (CMOS_INPUT = 0); padding
          && divisions != 20'd0
          && {1'b0, divisions} <= div_limit;
        return ok;
    endfunction

    always_comb begin
        logic args_ok;
        logic lvds_ok;
        frame_ok        = !rx_hdr_bad && rx_crc_ok && !rx_be_bad;
        exec_status     = ST_BAD_COMMAND;
        exec_leds       = 1'b0;
        exec_defer_stop = 1'b0;
        exec_usb_reset  = 1'b0;
        exec_sop        = SOP_NONE;
        exec_mask       = 4'd0;
        exec_args       = 256'd0;
        args_ok         = 1'b0;
        lvds_ok         = rx_arg[0] <= 32'd1 && rx_arg[1] <= 32'd3 &&
                          rx_arg[2] <= 32'd15 &&
                          (rx_arg[3] & 32'hE0E0_E0E0) == 32'd0 &&
                          (rx_arg[4] & 32'hE0E0_E0E0) == 32'd0;
        case (rx_opcode)
            OP_STATUS: begin
                exec_status = (rx_len == 32'd0 && pad_ok(rx_nz_end, 10'd0)) ? ST_OK : ST_BAD_ARGUMENT;
            end
            OP_STOP: begin
                if (!(rx_len == 32'd0 && pad_ok(rx_nz_end, 10'd0)))
                    exec_status = ST_BAD_ARGUMENT;
                else if (streaming_now && stop_pending && !stall_now)
                    exec_status = ST_BUSY;   // during a stall a second STOP replaces the first
                else
                    exec_status = ST_OK;
                exec_defer_stop = exec_status == ST_OK && streaming_now;
            end
            OP_START: begin
                // flags: bit 0 compact records (PROTOCOL.md 3.4), the rest 0
                args_ok = rx_len == 32'd8 && pad_ok(rx_nz_end, 10'd2) && rx_arg[1][31:1] == 31'd0;
            end
            OP_SET_LEDS: begin
                args_ok   = rx_len == 32'd4 && rx_arg[0][31:8] == 24'd0 && pad_ok(rx_nz_end, 10'd1);
                exec_leds = 1'b1;
            end
            OP_THRESH, OP_HYST: begin
                args_ok   = rx_len == 32'd20 && pad_ok(rx_nz_end, 10'd5) &&
                            chan_args_ok(rx_arg[0], rx_arg[1], rx_arg[2], rx_arg[3], rx_arg[4],
                                         rx_opcode == OP_THRESH ? CODE_MAX : 32'd256);
                exec_sop  = rx_opcode == OP_THRESH ? SOP_THRESH : SOP_HYST;
                exec_mask = rx_arg[0][3:0];
                exec_args[63:0] = {rx_arg[4][15:0], rx_arg[3][15:0], rx_arg[2][15:0], rx_arg[1][15:0]};
            end
            OP_LED1: begin
                args_ok  = rx_len == 32'd16 && pad_ok(rx_nz_end, 10'd4) &&
                           rx_arg[0] <= 32'd255 && rx_arg[1] <= 32'd255 &&
                           rx_arg[2] <= 32'd255 && rx_arg[3] <= 32'd3;
                exec_sop = SOP_LED1;
                exec_args[63:0] = {rx_arg[3][15:0], rx_arg[2][15:0], rx_arg[1][15:0], rx_arg[0][15:0]};
            end
            OP_LED2: begin
                args_ok  = rx_len == 32'd4 && pad_ok(rx_nz_end, 10'd1) && rx_arg[0] <= 32'd7;
                exec_sop = SOP_LED2;
                exec_args[63:0] = {48'd0, rx_arg[0][15:0]};
            end
            OP_PROBE, OP_READBACK, OP_GPX_READ_CONFIG, OP_GPX_RESET, OP_GPX_INIT,
            OP_GPX_READ_RESULTS: begin
                args_ok = rx_len == 32'd0 && pad_ok(rx_nz_end, 10'd0);
                case (rx_opcode)
                    OP_PROBE:           exec_sop = SOP_PROBE;
                    OP_READBACK:        exec_sop = SOP_READBACK;
                    OP_GPX_READ_CONFIG: exec_sop = SOP_GPX_READ_CONFIG;
                    OP_GPX_RESET:       exec_sop = SOP_GPX_RESET;
                    OP_GPX_INIT:        exec_sop = SOP_GPX_INIT;
                    default:            exec_sop = SOP_GPX_READ_RESULTS;
                endcase
            end
            OP_GPX_CONFIGURE: begin
                args_ok  = rx_len == 32'd20 && pad_ok(rx_nz_end, 10'd5) &&
                           gpx_cfg_ok(rx_arg[0], rx_arg[1], rx_arg[2], rx_arg[3], rx_arg[4]);
                exec_sop = SOP_GPX_CONFIGURE;
                exec_args[135:0] = {rx_arg[4][7:0], rx_arg[3], rx_arg[2], rx_arg[1], rx_arg[0]};
            end
            OP_LVDS_SET: begin
                args_ok  = rx_len == 32'd20 && pad_ok(rx_nz_end, 10'd5) && lvds_ok;
                exec_sop = SOP_LVDS_SET;
                exec_args[159:0] = {rx_arg[4], rx_arg[3], rx_arg[2], rx_arg[1], rx_arg[0]};
            end
            OP_LVDS_PHASE: begin
                args_ok  = rx_len == 32'd4 && pad_ok(rx_nz_end, 10'd1) && rx_arg[0] < 32'(PHASE_STEPS);
                exec_sop = SOP_LVDS_PHASE;
                exec_args[31:0] = rx_arg[0];
            end
            OP_LINK_TEST: begin
                args_ok  = rx_len == 32'd4 && pad_ok(rx_nz_end, 10'd1) &&
                           rx_arg[0] >= 32'd1 && rx_arg[0] <= 32'd100_000_000;
                exec_sop = SOP_LINK_TEST;
                exec_args[31:0] = rx_arg[0];
            end
            OP_USB_RESET: begin
                // Accepted at any time, also during a run; no response.
                exec_usb_reset = rx_len == 32'd4 && pad_ok(rx_nz_end, 10'd1) &&
                                 rx_arg[0] == USB_RESET_MAGIC;
                exec_status    = exec_usb_reset ? ST_OK : ST_BAD_ARGUMENT;
            end
            default: ;
        endcase
        // Every opcode except STATUS and STOP: BAD_ARGUMENT, then BUSY.
        if (rx_opcode != OP_STATUS && rx_opcode != OP_STOP && exec_status != ST_OK) begin
            if (rx_opcode == OP_START || rx_opcode == OP_SET_LEDS || exec_sop != SOP_NONE) begin
                if (!args_ok)
                    exec_status = ST_BAD_ARGUMENT;
                else if (streaming_now)
                    exec_status = ST_BUSY;
                else
                    exec_status = ST_OK;
            end
        end
        // A rejected command never reaches the controller.
        if (exec_status != ST_OK) begin
            exec_sop  = SOP_NONE;
            exec_leds = 1'b0;
        end
    end

    // ---------------------------------------------------------------------
    // Generator value selection
    // ---------------------------------------------------------------------
    // 64-bit records: two words each, the FIFO is read on the high word.
    assign gen_record_word = !gen_is_resp && !run_compact && gen_word >= 11'd16 &&
                             {1'b0, gen_word} < 12'd16 + {1'b0, gen_nrec, 1'b0};

    // Compact records (PROTOCOL.md 3.4).  Each payload word takes one cycle;
    // a record's words never straddle two frames: a marker starts only with
    // three words of room, an EPOCH word only with room for its event too.
    assign c_payload    = !gen_is_resp && run_compact && gen_word >= 11'd16;
    assign c_have       = !gen_padding && !gen_zero_fill && gen_taken != gen_nrec;
    assign c_marker     = fifo_dout[63];
    assign c_invalid    = !fifo_dout[63] && (fifo_dout[19:18] != 2'b00 || fifo_dout[17:12] == 6'h3F);
    assign c_epoch      = fifo_dout[43:32];
    assign c_need_epoch = !epoch_valid || c_epoch != epoch_q;
    assign c_room       = 11'd1023 - gen_word;
    assign c_fits       = c_marker ? (cm_phase != 2'd0 || c_room >= 11'd3)
                                   : (!c_need_epoch || c_room >= 11'd2);
    assign c_skip       = gen_state == G_WORD && c_payload && c_have && !fifo_empty && c_invalid;
    assign c_take       = gen_state == G_WORD && c_payload && c_have && !fifo_empty &&
                          (c_invalid || (c_fits && (c_marker ? cm_phase == 2'd2 : !c_need_epoch)));

    always_comb begin
        if (!c_have || !c_fits)
            c_word = PAD_WORD;
        else if (c_marker)
            case (cm_phase)
                2'd0:    c_word = {6'h3F, 2'b11, fifo_dout[62:60], fifo_dout[59:48], 9'd0};  // HEAD
                2'd1:    c_word = {6'h3F, 2'b01, fifo_dout[47:24]};                          // HI
                default: c_word = {6'h3F, 2'b10, fifo_dout[23:0]};                           // LO
            endcase
        else if (c_need_epoch)
            c_word = {6'h3F, 2'b00, 12'd0, c_epoch};                                         // EPOCH
        else
            c_word = {fifo_dout[17:0], fifo_dout[62:61], fifo_dout[31:20]};                  // event
    end

    assign gen_stall_now = gen_state == G_WORD && fifo_empty &&
                           ((gen_record_word && !gen_zero_fill) || (c_payload && c_have));
    assign gen_pop       = (gen_state == G_WORD && gen_record_word && !gen_zero_fill &&
                            !fifo_empty && gen_word[0]) || c_take;
    // An aborted run discards the FIFO (not while a DATA frame takes records).
    assign abort_pop     = run_abort && sstate == ST_DRAIN && !fifo_empty &&
                           (gen_state == G_IDLE || gen_is_resp);
    assign fifo_rd_en    = gen_pop || (sstate == ST_PURGE && !fifo_empty) || abort_pop;

    always_comb begin
        data_value = 32'd0;
        case (gen_word)
            11'd0:  data_value = MAGIC0;
            11'd1:  data_value = MAGIC1;
            11'd2:  data_value = 32'h0001_0001;  // version 1, DATA
            11'd3:  data_value = 32'd4096;
            11'd4:  data_value = run_id[31:0];
            11'd5:  data_value = run_id[63:32];
            11'd6:  data_value = generated_frames[31:0];
            11'd7:  data_value = generated_frames[63:32];
            11'd8:  data_value = records_generated[31:0];
            11'd9:  data_value = records_generated[63:32];
            11'd10: data_value = run_compact ? 32'd2 : 32'd1;   // record format
            11'd12: data_value = run_compact ? COMPACT_PAYLOAD_BYTES : {19'd0, gen_nrec, 3'd0};
            11'd14: data_value = frame_timestamp[31:0];
            11'd15: data_value = frame_timestamp[63:32];
            default: if (c_payload)
                data_value = c_word;
            else if (gen_record_word && !gen_zero_fill)
                data_value = gen_word[0] ? fifo_dout[63:32] : fifo_dout[31:0];
        endcase
    end

    always_comb begin
        resp_value = 32'd0;
        case (gen_word)
            11'd0:  resp_value = MAGIC0;
            11'd1:  resp_value = MAGIC1;
            11'd2:  resp_value = 32'h0003_0001;  // version 1, RESPONSE
            11'd3:  resp_value = 32'd4096;
            11'd4:  resp_value = snap_run[31:0];
            11'd5:  resp_value = snap_run[63:32];
            11'd6:  resp_value = snap_txn[31:0];
            11'd7:  resp_value = snap_txn[63:32];
            11'd10: resp_value = snap_opcode;
            11'd12: resp_value = RESP_BYTES;
            11'd13: resp_value = snap_status;
            11'd14: resp_value = snap_timestamp[31:0];
            11'd15: resp_value = snap_timestamp[63:32];
            // Payload: 125 little-endian u32 fields (PROTOCOL.md 4).
            11'd16: resp_value = snap_opcode;                                // 0
            11'd17: resp_value = DESIGN_VERSION;                             // 1
            11'd18: resp_value = {29'd0, snap_fault};                        // 2
            11'd19: resp_value = snap_ok;                                    // 3
            11'd20: resp_value = snap_bad;                                   // 4
            11'd21: resp_value = {24'd0, snap_led};                          // 5
            11'd22: resp_value = {24'd0, snap_led_valid, brd_w[6][6:0]};     // 6
            11'd49: resp_value = CODE_MAX;                                   // 33
            11'd107: resp_value = {27'd0, snap_stop_pending, brd_w[91][3:2],
                                   snap_draining, snap_capreq};              // 91
            11'd108: resp_value = snap_window;                               // 92
            11'd109: resp_value = snap_records[31:0];                        // 93
            11'd110: resp_value = snap_records[63:32];                       // 94
            11'd111: resp_value = snap_frames[31:0];                         // 95
            11'd112: resp_value = snap_frames[63:32];                        // 96
            11'd118: resp_value = snap_stall[31:0];                          // 102
            11'd119: resp_value = snap_stall[63:32];                         // 103
            11'd120: resp_value = snap_rxf_tx[31:0];                         // 104
            11'd121: resp_value = snap_rxf_tx[63:32];                        // 105
            11'd122: resp_value = snap_cur_run[31:0];                        // 106
            11'd123: resp_value = snap_cur_run[63:32];                       // 107
            11'd124: resp_value = 32'(LCLK_MAX_KHZ);                         // 108
            11'd125: resp_value = 32'(COARSE_PS);                            // 109
            11'd126: resp_value = {8'd0, 8'd4, 16'(PHASE_STEPS)};            // 110
            11'd127: resp_value = snap_compact_invalid;                      // 111
            11'd128: resp_value = snap_compact ? 32'd2 : 32'd1;              // 112
            // Link-stall record (release 4) and release 5 fields, copied
            // when the response starts.
            11'd129: resp_value = snap_rec_count;                            // 113
            11'd130: resp_value = snap_rec_flags;                            // 114
            11'd131: resp_value = snap_rec_cycles[31:0];                     // 115
            11'd132: resp_value = {24'd0, snap_rec_cycles[39:32]};           // 116
            11'd133: resp_value = snap_rec_frames;                           // 117
            11'd134: resp_value = snap_rec_max_wait;                         // 118
            11'd135: resp_value = snap_rec_pre_wait;                         // 119
            11'd136: resp_value = snap_unanswered;                           // 120
            11'd137: resp_value = snap_abort_records;                        // 121
            11'd138: resp_value = snap_abort_frames;                         // 122
            11'd139: resp_value = snap_usb_resets;                           // 123
            11'd140: resp_value = {31'd0, snap_aborted};                     // 124
            default: begin
                // 7..90 (except 33) and 97..101: controller result words.
                if ((gen_word >= 11'd23 && gen_word <= 11'd106) ||
                    (gen_word >= 11'd113 && gen_word <= 11'd117))
                    resp_value = brd_w[7'(gen_word - 11'd16)];
            end
        endcase
    end

    assign gen_value = gen_is_resp ? resp_value : data_value;
    assign gen_write = gen_pipe_valid || gen_state == G_CRC;
    assign gen_write_addr = {gen_is_resp ? 2'd2 : {1'b0, generated_frames[0]},
                             gen_state == G_CRC ? 10'd1023 : gen_addr_q};
    assign gen_write_data = gen_state == G_CRC ? ~crc_state : gen_value_q;

    // A DATA frame is on the bus or is being granted it this cycle.  A response
    // snapshot waits for it, so every started frame is counted as sent.
    assign data_tx_busy = (state inside {S_TX_SETUP, S_TX_BURST, S_TX_DONE} && !tx_is_resp) ||
                          (tx_start && !resp_ready);

    assign flush_expired    = flush_count >= 24'(FLUSH_CYCLES);
    assign data_on_bus      = (state inside {S_TX_SETUP, S_TX_BURST, S_TX_DONE} && !tx_is_resp) ||
                              (tx_start && !resp_ready);
    // Frames an aborted run discards this cycle: ready slots not on the bus,
    // and the frame whose generation ends now.
    for (genvar i = 0; i < 2; i++) begin : g_abort_drop
        assign abort_drop[i] = run_abort && sstate == ST_DRAIN && ready[i] &&
                               !(data_on_bus && (state == S_IDLE ? sent_frames[0] : tx_slot[0]) == 1'(i));
    end
    assign abort_frame_inc = 2'(abort_drop[0]) + 2'(abort_drop[1]) +
                             2'(gen_state == G_CRC && !gen_is_resp && run_abort);
    assign data_gen_allowed = (sstate == ST_RUN || sstate == ST_DRAIN) && !run_abort &&
                              !ready[generated_frames[0]] && fifo_rd_count != '0 &&
                              (fifo_rd_count >= FIFO_COUNT_W'(run_compact ? MAX_WORDS : MAX_RECORDS) ||
                               flush_expired ||
                               sstate == ST_DRAIN) &&
                              !(state inside {S_TX_SETUP, S_TX_BURST, S_TX_DONE} && !tx_is_resp &&
                                tx_slot[0] == generated_frames[0]);

    // The run has ended and everything captured has been sent.
    // Registered terms only (no DATA frame is on the bus; with no ready slot
    // none can start), so this never feeds back into bus ownership.
    assign drained = sstate == ST_DRAIN && guard_count == 8'(GUARD_CYCLES) && fifo_empty &&
                     fifo_rd_count == '0 && gen_state == G_IDLE && ready == 2'b00 &&
                     !(state inside {S_TX_SETUP, S_TX_BURST, S_TX_DONE} && !tx_is_resp);
    assign final_wait = drained;

    // In S_IDLE the RAM keeps reading word 0 of the slot that would be sent
    // next, so the grant cycle (whose timing comes from the preset ownership
    // registers) changes neither the read enable nor the address.
    assign tx_read = state == S_IDLE || state == S_TX_SETUP ||
                     (accepted_write && tx_count < FRAME_WORDS - 2);
    assign tx_read_address = state == S_IDLE ? {tx_slot_sel, 10'd0} : {tx_slot, tx_read_addr};

    // One write port (generator) and one read port (transmit); no reset, so
    // the RAM infers as block RAM.  Contents become visible only through a
    // ready flag set after the CRC word.
    always_ff @(posedge ft_capture_clk) begin
        if (gen_write)
            frames[gen_write_addr] <= gen_write_data;
        if (tx_read)
            tx_word <= frames[tx_read_address];
    end

    always_ff @(posedge ft_capture_clk) begin
        if (state == S_TX_SETUP || (accepted_write && tx_count != FRAME_WORDS - 1))
            launch_word <= tx_word;
    end

    // Handshake field registers: no reset, so they never change while the
    // controller may be latching them (they change only when the handshake
    // is idle and the controller has acknowledged everything); controller
    // result words likewise are copied only on the synchronized acknowledge.
    always_ff @(posedge ft_capture_clk) begin
        if (state == S_CMD_EXEC && frame_ok && hs_state == H_IDLE) begin
            hs_op   <= exec_sop;
            hs_mask <= exec_mask;
            hs_args <= exec_args;
        end else if (hs_state == H_IDLE && sstate == ST_DRAIN && drained &&
                     !resp_outstanding && rx_count == 11'd0 && state == S_IDLE) begin
            hs_op <= SOP_NONE;       // the final handshake of a run
        end
        if (hs_capture) begin
            for (int w = 0; w < 102; w++)
                brd_w[w] <= sys_res[32*w +: 32];
        end
    end

    assign hs_capture = hs_state == H_REQ && hs_ack_sync[1];

    // ---------------------------------------------------------------------
    // Main sequential logic.  Synchronous reset: async_safe stays asserted for
    // two capture edges after the clock returns, so this state clears before
    // the ownership registers can grant anything.
    // ---------------------------------------------------------------------
    always_ff @(posedge ft_capture_clk) begin
        if (async_safe) begin
            state            <= S_IDLE;
            rxf_q            <= 1'b0;
            txe_q            <= 1'b0;
            rx_count         <= 11'd0;
            rx_accept_q      <= 1'b0;
            rx_index_q       <= 10'd0;
            rx_idle_count    <= 20'd0;
            rx_crc           <= 32'hffffffff;
            rx_crc_ok        <= 1'b0;
            rx_hdr_bad       <= 1'b0;
            rx_be_bad        <= 1'b0;
            rx_nz_end        <= 10'd0;
            rx_run           <= 64'd0;
            rx_txn           <= 64'd0;
            rx_opcode        <= 32'd0;
            rx_len           <= 32'd0;
            for (int i = 0; i < 8; i++)
                rx_arg[i] <= 32'd0;
            led_mask         <= 8'd0;
            led_valid        <= 1'b0;
            led_user         <= 8'd0;
            command_seen     <= 1'b0;
            cmd_ok_count     <= 32'd0;
            cmd_bad_count    <= 32'd0;
            rx_timeout_seen  <= 1'b0;
            underrun_seen    <= 1'b0;
            hs_state         <= H_IDLE;
            hs_settle        <= 2'd0;
            hs_sys_op        <= 1'b0;
            hs_final         <= 1'b0;
            hs_req           <= 1'b0;
            resp_req         <= 1'b0;
            resp_opcode      <= 32'd0;
            resp_status      <= 32'd0;
            resp_run         <= 64'd0;
            resp_txn         <= 64'd0;
            resp_generating  <= 1'b0;
            resp_ready       <= 1'b0;
            sstate           <= ST_IDLE;
            streaming        <= 1'b0;
            stream_en        <= 1'b0;
            run_window       <= 32'd0;
            start_window     <= 32'd0;
            start_compact    <= 1'b0;
            run_compact      <= 1'b0;
            compact_invalid  <= 32'd0;
            snap_compact_invalid <= 32'd0;
            snap_compact     <= 1'b0;
            gen_padding      <= 1'b0;
            gen_taken        <= 10'd0;
            gen_dwords       <= 10'd0;
            cm_phase         <= 2'd0;
            epoch_q          <= 12'd0;
            epoch_valid      <= 1'b0;
            stop_pending     <= 1'b0;
            stop_txn         <= 64'd0;
            stop_run         <= 64'd0;
            run_id           <= 64'd0;
            start_txn        <= 64'd0;
            guard_count      <= 8'd0;
            arm_count        <= 24'd0;
            flush_count      <= 24'd0;
            gen_state        <= G_IDLE;
            gen_is_resp      <= 1'b0;
            ready            <= 2'b00;
            slot_nrec[0]     <= 10'd0;
            slot_nrec[1]     <= 10'd0;
            gen_nrec         <= 10'd0;
            gen_zero_fill    <= 1'b0;
            gen_stall        <= 12'd0;
            generated_frames <= 64'd0;
            records_generated <= 64'd0;
            sent_frames      <= 64'd0;
            records_sent     <= 64'd0;
            ft_cycles        <= 64'd0;
            frame_timestamp  <= 64'd0;
            crc_state        <= 32'hffffffff;
            gen_word         <= 11'd0;
            gen_value_q      <= 32'd0;
            gen_addr_q       <= 10'd0;
            gen_pipe_valid   <= 1'b0;
            tx_is_resp       <= 1'b0;
            tx_slot          <= 2'd0;
            tx_count         <= 11'd0;
            tx_read_addr     <= 10'd0;
            stall_cycles     <= 64'd0;
            rxf_tx_cycles    <= 64'd0;
            gap_count        <= 8'(LONG_GAP_CYCLES);
            long_gap         <= 1'b0;
            rx_via_stall     <= 1'b0;
            run_abort        <= 1'b0;
            run_aborted      <= 1'b0;
            unanswered       <= 32'd0;
            abort_records    <= 32'd0;
            abort_frames     <= 32'd0;
        end else begin
            state     <= state_next;
            ft_cycles <= ft_cycles + 64'd1;
            streaming <= streaming_now;      // registered for the Au-domain LED synchronizer
            rxf_q     <= !ft_rxf_n;
            txe_q     <= !ft_txe_n;
            led_user  <= led_mask;

            // ---- Receive: count, then parse one edge later -------------
            if (state == S_IDLE && own_granted == OWN_FT601 && rx_count == 11'd0)
                rx_via_stall <= !rx_normal;
            rx_accept_q <= accepted_read;
            rx_index_q  <= rx_count[9:0];
            if (accepted_read)
                rx_count <= rx_count + 11'd1;

            if (rx_accept_q) begin
                rx_idle_count <= 20'd0;
                if (be_in_q != 4'hf)
                    rx_be_bad <= 1'b1;
                if (rx_index_q != 10'd1023)
                    rx_crc <= crc_word(rx_crc, data_in_q);
                else
                    rx_crc_ok <= data_in_q == ~rx_crc;
                case (rx_index_q)
                    10'd0:  if (data_in_q != MAGIC0) rx_hdr_bad <= 1'b1;
                    10'd1:  if (data_in_q != MAGIC1) rx_hdr_bad <= 1'b1;
                    10'd2:  if (data_in_q != 32'h0002_0001) rx_hdr_bad <= 1'b1;  // v1, COMMAND
                    10'd3:  if (data_in_q != 32'd4096) rx_hdr_bad <= 1'b1;
                    10'd4:  rx_run[31:0]  <= data_in_q;
                    10'd5:  rx_run[63:32] <= data_in_q;
                    10'd6:  rx_txn[31:0]  <= data_in_q;
                    10'd7:  rx_txn[63:32] <= data_in_q;
                    10'd10: rx_opcode <= data_in_q;
                    10'd12: rx_len    <= data_in_q;
                    10'd8, 10'd9, 10'd11, 10'd13, 10'd14, 10'd15:
                        if (data_in_q != 32'd0) rx_hdr_bad <= 1'b1;
                    default: begin
                        if (rx_index_q >= 10'd16 && rx_index_q <= 10'd23)
                            rx_arg[rx_index_q[2:0]] <= data_in_q;
                    end
                endcase
                if (rx_index_q >= 10'd16 && rx_index_q <= 10'd1022 && data_in_q != 32'd0)
                    rx_nz_end <= rx_index_q - 10'd15;
            end else if (state == S_IDLE && rx_count != 11'd0) begin
                // A partial command whose remaining words never arrive is
                // discarded so that the next command frame realigns.
                if (rx_idle_count == 20'(RX_TIMEOUT_CYCLES - 1)) begin
                    rx_idle_count   <= 20'd0;
                    rx_count        <= 11'd0;
                    rx_crc          <= 32'hffffffff;
                    rx_hdr_bad      <= 1'b0;
                    rx_be_bad       <= 1'b0;
                    rx_nz_end       <= 10'd0;
                    cmd_bad_count   <= cmd_bad_count + 32'd1;
                    rx_timeout_seen <= 1'b1;
                end else begin
                    rx_idle_count <= rx_idle_count + 20'd1;
                end
            end

            // ---- Controller handshake ------------------------------------
            case (hs_state)
                H_IDLE: begin
                    if (sstate == ST_DRAIN && drained && !resp_outstanding &&
                        rx_count == 11'd0 && state == S_IDLE) begin
                        // Final handshake of a run (fields loaded above).
                        hs_final  <= 1'b1;
                        hs_sys_op <= 1'b0;
                        hs_settle <= 2'd0;
                        hs_state  <= H_SETTLE;
                        sstate    <= ST_FINAL;
                    end
                end
                H_SETTLE: begin
                    if (hs_settle == 2'd3)
                        hs_state <= H_WAIT_IDLE;
                    else
                        hs_settle <= hs_settle + 2'd1;
                end
                H_WAIT_IDLE: begin
                    if (hs_idle_sync[1]) begin
                        hs_req   <= 1'b1;
                        hs_state <= H_REQ;
                    end
                end
                H_REQ: begin
                    if (hs_ack_sync[1]) begin
                        // hs_capture copies the controller results this cycle.
                        hs_req   <= 1'b0;
                        hs_state <= H_RESULT;
                    end
                end
                H_RESULT: begin
                    // Uses only the captured copy (brd_w).
                    resp_req <= 1'b1;
                    if (hs_final) begin
                        hs_final <= 1'b0;
                        sstate   <= ST_IDLE;
                        run_abort <= 1'b0;
                        resp_status <= ST_OK;
                        if (stop_pending) begin
                            stop_pending <= 1'b0;
                            resp_opcode  <= OP_STOP;
                            resp_run     <= stop_run;
                            resp_txn     <= stop_txn;
                        end else begin
                            resp_opcode  <= OP_RUN_COMPLETE;
                            resp_run     <= run_id;
                            resp_txn     <= start_txn;
                        end
                    end else if (resp_status == ST_OK) begin
                        if (hs_sys_op && brd_w[0][1])
                            resp_status <= ST_NOT_READY;
                        else if (hs_sys_op && brd_w[0][0])
                            resp_status <= ST_DEVICE_ERROR;
                        else if (resp_opcode == OP_START) begin
                            // Compact records need a reference index of 12 to
                            // 24 bits and at most 18 stop bits (field 61).
                            if (!brd_w[0][2] ||
                                (start_compact && !(brd_w[61][16] && brd_w[61][7:0] >= 8'd12 &&
                                                    brd_w[61][7:0] <= 8'd24 && brd_w[61][15:8] <= 8'd18))) begin
                                resp_status <= ST_NOT_READY;
                            end else begin
                                // Start a run: discard stale records first.
                                sstate            <= ST_PURGE;
                                run_id            <= resp_run;
                                start_txn         <= resp_txn;
                                run_window        <= start_window;
                                guard_count       <= 8'd0;
                                generated_frames  <= 64'd0;
                                records_generated <= 64'd0;
                                sent_frames       <= 64'd0;
                                records_sent      <= 64'd0;
                                stall_cycles      <= 64'd0;
                                rxf_tx_cycles     <= 64'd0;
                                run_compact       <= start_compact;
                                compact_invalid   <= 32'd0;
                                run_abort         <= 1'b0;
                                run_aborted       <= 1'b0;
                                abort_records     <= 32'd0;
                                abort_frames      <= 32'd0;
                                epoch_valid       <= 1'b0;
                                cm_phase          <= 2'd0;
                            end
                        end
                    end
                    hs_state <= H_RELEASE;
                end
                H_RELEASE: begin
                    if (!hs_ack_sync[1])
                        hs_state <= H_IDLE;
                end
                default: hs_state <= H_IDLE;
            endcase

            // ---- Run state -----------------------------------------------
            case (sstate)
                ST_PURGE: begin
                    // Records left from an earlier run are read and dropped
                    // (fifo_rd_en); lvds_rx must have finished that run.
                    if (!fifo_empty || cap_sync[1]) begin
                        guard_count <= 8'd0;
                    end else if (guard_count == 8'(GUARD_CYCLES)) begin
                        stream_en <= 1'b1;
                        arm_count <= 24'd0;
                        sstate    <= ST_ARM;
                    end else begin
                        guard_count <= guard_count + 8'd1;
                    end
                end
                ST_ARM: begin
                    if (cap_sync[1]) begin
                        sstate <= ST_RUN;
                    end else if (arm_count == 24'(ARM_TIMEOUT)) begin
                        stream_en   <= 1'b0;
                        guard_count <= 8'd0;
                        sstate      <= ST_DRAIN;
                    end else begin
                        arm_count <= arm_count + 24'd1;
                    end
                end
                ST_RUN: begin
                    if (stop_pending || wdone_sync[1] || !cap_sync[1]) begin
                        stream_en   <= 1'b0;
                        guard_count <= 8'd0;
                        sstate      <= ST_DRAIN;
                    end
                end
                ST_DRAIN: begin
                    stream_en <= 1'b0;
                    if (cap_sync[1])
                        guard_count <= 8'd0;
                    else if (guard_count != 8'(GUARD_CYCLES))
                        guard_count <= guard_count + 8'd1;
                end
                default: ;   // ST_IDLE, ST_FINAL (left in H_RESULT)
            endcase

            // ---- Flush timer ---------------------------------------------
            if (gen_state == G_IDLE && !resp_req && data_gen_allowed)   // a DATA frame starts
                flush_count <= 24'd0;
            else if ((sstate == ST_RUN || sstate == ST_DRAIN) && fifo_rd_count != '0)
                flush_count <= flush_expired ? flush_count : flush_count + 24'd1;
            else
                flush_count <= 24'd0;

            // ---- Generator -----------------------------------------------
            if (gen_pipe_valid)
                crc_state <= crc_word(crc_state, gen_value_q);
            case (gen_state)
                G_IDLE: begin
                    gen_pipe_valid <= 1'b0;
                    if (resp_req && !resp_ready && !data_tx_busy) begin
                        gen_state       <= G_WORD;
                        gen_is_resp     <= 1'b1;
                        resp_generating <= 1'b1;
                        gen_word        <= 11'd0;
                        crc_state       <= 32'hffffffff;
                        resp_req        <= 1'b0;
                        snap_opcode     <= resp_opcode;
                        snap_status     <= resp_status;
                        snap_run        <= resp_run;
                        snap_txn        <= resp_txn;
                        snap_timestamp  <= ft_cycles;
                        snap_ok         <= cmd_ok_count;
                        snap_bad        <= cmd_bad_count;
                        snap_fault      <= {underrun_seen, rx_timeout_seen, clock_lost_sync[1]};
                        snap_led        <= led_mask;
                        snap_led_valid  <= led_valid;
                        snap_capreq     <= sstate inside {ST_PURGE, ST_ARM, ST_RUN};
                        snap_draining   <= sstate inside {ST_DRAIN, ST_FINAL};
                        snap_stop_pending <= stop_pending;
                        snap_window     <= run_window;
                        snap_records    <= records_sent;
                        snap_frames     <= sent_frames;
                        snap_stall      <= stall_cycles;
                        snap_rxf_tx     <= rxf_tx_cycles;
                        snap_cur_run    <= run_id;
                        snap_compact_invalid <= compact_invalid;
                        snap_compact    <= run_compact;
                        snap_rec_count  <= rec_count;
                        snap_rec_flags  <= {6'd0, rec_words, 9'd0, rec_rxf_seen, rec_rxf_at,
                                            rec_stop, rec_run, rec_resp, rec_mid, rec_ended};
                        snap_rec_cycles <= rec_cycles;
                        snap_rec_frames <= rec_frames;
                        snap_rec_max_wait <= rec_max_wait;
                        snap_rec_pre_wait <= rec_pre_wait;
                        snap_unanswered <= unanswered;
                        snap_abort_records <= abort_records;
                        snap_abort_frames <= abort_frames;
                        snap_usb_resets <= usb_reset_count;
                        snap_aborted    <= run_aborted;
                    end else if (!resp_req && data_gen_allowed) begin
                        gen_state       <= G_WORD;
                        gen_is_resp     <= 1'b0;
                        gen_word        <= 11'd0;
                        gen_zero_fill   <= 1'b0;
                        gen_stall       <= 12'd0;
                        crc_state       <= 32'hffffffff;
                        frame_timestamp <= ft_cycles;
                        gen_padding     <= 1'b0;
                        gen_taken       <= 10'd0;
                        gen_dwords      <= 10'd0;
                        if (run_compact)
                            gen_nrec <= (fifo_rd_count >= FIFO_COUNT_W'(MAX_WORDS)) ?
                                        MAX_WORDS : 10'(fifo_rd_count);
                        else
                            gen_nrec <= (fifo_rd_count >= FIFO_COUNT_W'(MAX_RECORDS)) ?
                                        MAX_RECORDS : 10'(fifo_rd_count);
                    end
                end
                // One word per cycle; the pipeline register writes it to the
                // frame store and folds it into the CRC a cycle later.  A
                // record word waits (no write) while the FIFO output is not
                // yet valid; after STALL_LIMIT cycles the rest of the frame's
                // records are zero and fault bit 2 is set (never expected:
                // the frame takes only records already counted in the FIFO).
                // Compact: an invalid event is taken without a word (c_skip);
                // a record that does not fit starts the PAD tail.
                G_WORD: begin
                    if (c_take)
                        gen_taken <= gen_taken + 10'd1;
                    if (gen_stall_now) begin
                        gen_pipe_valid <= 1'b0;
                        if (gen_stall == 12'(STALL_LIMIT)) begin
                            gen_zero_fill <= 1'b1;
                            underrun_seen <= 1'b1;
                        end else begin
                            gen_stall <= gen_stall + 12'd1;
                        end
                    end else if (c_skip) begin
                        gen_pipe_valid <= 1'b0;
                        if (compact_invalid != 32'hFFFF_FFFF)
                            compact_invalid <= compact_invalid + 32'd1;
                    end else begin
                        gen_value_q    <= gen_value;
                        gen_addr_q     <= gen_word[9:0];
                        gen_pipe_valid <= 1'b1;
                        if (gen_word == 11'd1022)
                            gen_state <= G_FLUSH;
                        else
                            gen_word <= gen_word + 11'd1;
                        if (c_payload && c_have) begin
                            if (!c_fits) begin
                                gen_padding <= 1'b1;
                            end else begin
                                gen_dwords <= gen_dwords + 10'd1;
                                if (c_marker) begin
                                    cm_phase <= cm_phase == 2'd2 ? 2'd0 : cm_phase + 2'd1;
                                end else if (c_need_epoch) begin
                                    epoch_q     <= c_epoch;
                                    epoch_valid <= 1'b1;
                                end
                            end
                        end
                    end
                end
                G_FLUSH: begin
                    gen_pipe_valid <= 1'b0;
                    gen_state      <= G_CRC;
                end
                G_CRC: begin
                    gen_state <= G_IDLE;
                    if (gen_is_resp) begin
                        resp_generating <= 1'b0;
                        resp_ready      <= 1'b1;
                    end else if (run_abort) begin
                        // The run was ended by a STOP during a stall: the
                        // frame is discarded (counted with abort_drop below).
                    end else begin
                        ready[generated_frames[0]]     <= 1'b1;
                        slot_nrec[generated_frames[0]] <= run_compact ? gen_dwords : gen_nrec;
                        generated_frames  <= generated_frames + 64'd1;
                        records_generated <= records_generated + 64'(run_compact ? gen_dwords : gen_nrec);
                    end
                end
                default: gen_state <= G_IDLE;
            endcase

            // ---- Transmit ------------------------------------------------
            if (tx_start) begin
                tx_is_resp   <= resp_ready;
                tx_slot      <= tx_slot_sel;
                tx_read_addr <= 10'd1;
                tx_count     <= 11'd0;
            end
            if (state == S_TX_SETUP)
                tx_read_addr <= tx_read_addr + 10'd1;
            if (txe_wait)
                stall_cycles <= stall_cycles + 64'd1;
            if (state inside {S_TX_SETUP, S_TX_BURST} && rxf_q)
                rxf_tx_cycles <= rxf_tx_cycles + 64'd1;
            // Released cycles after each DATA frame: MIN_GAP_CYCLES, and
            // LONG_GAP_CYCLES after every LONG_GAP_EVERY-th frame so that an
            // FT601 which presents a waiting command only after WR_N has been
            // high for a while (Test_project release-9 finding; the release-10
            // model's hypothesis) still gets the chance while DATA keeps the
            // bus busy.
            if (state == S_TX_DONE && !tx_is_resp) begin
                gap_count <= 8'd0;
                long_gap  <= ((sent_frames + 64'd1) & 64'(LONG_GAP_EVERY - 1)) == 64'd0;
            end else if (!gap_ok) begin
                gap_count <= gap_count + 8'd1;
            end
            if (state == S_TX_BURST) begin
                if (accepted_write) begin
                    if (tx_count < FRAME_WORDS - 2)
                        tx_read_addr <= tx_read_addr + 10'd1;
                    tx_count <= tx_count + 11'd1;
                end else begin
                    stall_cycles <= stall_cycles + 64'd1;
                end
            end
            if (state == S_TX_DONE) begin
                if (tx_is_resp) begin
                    resp_ready <= 1'b0;
                end else begin
                    ready[tx_slot[0]] <= 1'b0;
                    sent_frames  <= sent_frames + 64'd1;
                    records_sent <= records_sent + 64'(slot_nrec[tx_slot[0]]);
                end
            end

            // ---- Command execution (bus is idle; no response outstanding) --
            if (state == S_CMD_EXEC) begin
                rx_count   <= 11'd0;
                rx_crc     <= 32'hffffffff;
                rx_crc_ok  <= 1'b0;
                rx_hdr_bad <= 1'b0;
                rx_be_bad  <= 1'b0;
                rx_nz_end  <= 10'd0;
                if (!frame_ok) begin
                    cmd_bad_count <= cmd_bad_count + 32'd1;
                end else if (exec_usb_reset) begin
                    // RESET_USB: no response (top_tdc releases the bus first).
                    cmd_ok_count <= cmd_ok_count + 32'd1;
                    command_seen <= 1'b1;
                end else if (cmd_blocked) begin
                    // Read during a stall while no response can be made: only
                    // STOP acts (it takes the place of a waiting response);
                    // anything else is dropped and counted.
                    if (rx_opcode == OP_STOP && exec_status == ST_OK) begin
                        cmd_ok_count <= cmd_ok_count + 32'd1;
                        command_seen <= 1'b1;
                        if (resp_ready) begin
                            resp_ready <= 1'b0;
                            if (unanswered != 32'hFFFF_FFFF)
                                unanswered <= unanswered + 32'd1;
                        end
                        if (streaming_now) begin
                            stop_pending <= 1'b1;
                            stop_txn     <= rx_txn;
                            stop_run     <= rx_run;
                        end else begin
                            resp_opcode <= OP_STOP;
                            resp_status <= ST_OK;
                            resp_run    <= rx_run;
                            resp_txn    <= rx_txn;
                            hs_sys_op   <= 1'b0;
                            hs_final    <= 1'b0;
                            hs_settle   <= 2'd0;
                            hs_state    <= H_SETTLE;
                        end
                    end else if (unanswered != 32'hFFFF_FFFF) begin
                        unanswered <= unanswered + 32'd1;
                    end
                end else begin
                    cmd_ok_count <= cmd_ok_count + 32'd1;
                    command_seen <= 1'b1;
                    if (exec_defer_stop) begin
                        // Answered after the last DATA frame of the run.
                        stop_pending <= 1'b1;
                        stop_txn     <= rx_txn;
                        stop_run     <= rx_run;
                    end else begin
                        resp_opcode  <= rx_opcode;
                        resp_status  <= exec_status;
                        resp_run     <= rx_run;
                        resp_txn     <= rx_txn;
                        hs_sys_op    <= exec_sop != SOP_NONE;
                        hs_final     <= 1'b0;
                        hs_settle    <= 2'd0;
                        hs_state     <= H_SETTLE;
                        if (rx_opcode == OP_START) begin
                            start_window  <= rx_arg[0];
                            start_compact <= rx_arg[1][0];
                        end
                        if (exec_leds) begin
                            led_mask  <= rx_arg[0][7:0];
                            led_valid <= 1'b1;
                        end
                    end
                end
            end

            // ---- STOP during a stall: end the run at once (release 5) ----
            if (stall_now && stop_pending && !run_abort &&
                sstate inside {ST_PURGE, ST_ARM, ST_RUN, ST_DRAIN}) begin
                run_abort   <= 1'b1;
                run_aborted <= 1'b1;
            end
            if (run_abort && sstate == ST_DRAIN) begin
                // DATA slots not on the bus are discarded (one on the bus
                // finishes and counts as sent).
                for (int i = 0; i < 2; i++)
                    if (abort_drop[i])
                        ready[i] <= 1'b0;
                if (abort_pop && abort_records != 32'hFFFF_FFFF)
                    abort_records <= abort_records + 32'd1;
            end
            if (abort_frame_inc != 2'd0)
                abort_frames <= (abort_frames > 32'hFFFF_FFFF - 32'(abort_frame_inc)) ?
                                32'hFFFF_FFFF : abort_frames + 32'(abort_frame_inc);
        end
    end

    // RESET_USB request toggle and count: no reset (they survive the FT clock
    // stopping, which the reset itself causes).
    always_ff @(posedge ft_capture_clk) begin
        if (!async_safe && state == S_CMD_EXEC && frame_ok && exec_usb_reset) begin
            usb_toggle <= !usb_toggle;
            if (usb_reset_count != 32'hFFFF_FFFF)
                usb_reset_count <= usb_reset_count + 32'd1;
        end
    end
    assign usb_reset_toggle = usb_toggle;

    // ---------------------------------------------------------------------
    // Link-stall indicator (release 4)
    // ---------------------------------------------------------------------
    always_ff @(posedge ft_capture_clk) begin
        if (async_safe) begin
            wait_cycles <= 40'd0;
            stall_now   <= 1'b0;
            stall_seen  <= 1'b0;
        end else if (!tx_blocked) begin
            wait_cycles <= 40'd0;
            stall_now   <= 1'b0;
        end else begin
            if (wait_cycles != {40{1'b1}})
                wait_cycles <= wait_cycles + 40'd1;
            if (stall_begins) begin
                stall_now  <= 1'b1;
                stall_seen <= 1'b1;
            end
        end
    end

    // The record: no reset, and frozen while async_safe is high (link down,
    // reset button), so the last stall's description survives both.
    always_ff @(posedge ft_capture_clk) begin
        if (!async_safe) begin
            if (stall_begins) begin
                if (rec_count != 32'hFFFF_FFFF)
                    rec_count <= rec_count + 32'd1;
                rec_ended    <= 1'b0;
                rec_mid      <= state == S_TX_BURST;
                rec_resp     <= state == S_TX_BURST ? tx_is_resp : resp_ready;
                rec_run      <= streaming_now;
                rec_stop     <= stop_pending;
                rec_rxf_at   <= rxf_q;
                rec_rxf_seen <= rxf_q;
                rec_words    <= state == S_TX_BURST ? tx_count[9:0] : 10'd0;
                rec_cycles   <= wait_cycles + 40'd1;
                rec_frames   <= sent_frames[31:0];
            end else if (stall_now) begin
                if (tx_blocked) begin
                    if (wait_cycles != {40{1'b1}})
                        rec_cycles <= wait_cycles + 40'd1;
                    if (rxf_q)
                        rec_rxf_seen <= 1'b1;
                end else begin
                    rec_ended <= 1'b1;
                end
            end
            // Longest wait that ended without becoming a stall (a stall is
            // recorded above); its value when the last stall began.
            if (!tx_blocked && wait_cycles != 40'd0 && wait_cycles < 40'(STALL_DETECT_CYCLES) &&
                wait_cycles[31:0] > rec_max_wait)
                rec_max_wait <= wait_cycles[31:0];
            if (stall_begins)
                rec_pre_wait <= rec_max_wait;
        end
    end

    // ---------------------------------------------------------------------
    // Pin-facing launch and tri-state registers (all IOB).
    // ---------------------------------------------------------------------
    (* IOB = "TRUE" *) logic [31:0] data_q;
    (* IOB = "TRUE" *) logic [3:0]  be_q;
    (* IOB = "TRUE" *) logic [31:0] data_t_q;
    (* IOB = "TRUE" *) logic [3:0]  be_t_q;
    (* IOB = "TRUE" *) logic        wr_q;
    (* IOB = "TRUE" *) logic        rd_q;
    (* IOB = "TRUE" *) logic        oe_q;

    assign ft_data_o = data_q;
    assign ft_be_o   = be_q;
    assign ft_data_t = data_t_q;
    assign ft_be_t   = be_t_q;
    assign ft_wr_n   = wr_q;
    assign ft_rd_n   = rd_q;
    assign ft_oe_n   = oe_q;

    always_ff @(negedge ft_launch_clk or posedge async_safe) begin
        if (async_safe) begin
            data_q   <= 32'd0;
            be_q     <= 4'd0;
            data_t_q <= 32'hffff_ffff;
            be_t_q   <= 4'hf;
            wr_q     <= 1'b1;
            rd_q     <= 1'b1;
            oe_q     <= 1'b1;
        end else begin
            data_q   <= launch_word;
            be_q     <= 4'hf;
            data_t_q <= {32{fpga_released}};
            be_t_q   <= {4{fpga_released}};
            wr_q     <= wr_idle;
            rd_q     <= rd_idle;
            oe_q     <= ft_oe_idle;
        end
    end

`ifndef SYNTHESIS
    always @(posedge ft_capture_clk) begin
        if (!async_safe) begin
            assert (fpga_released || ft_oe_idle)
                else $fatal(1, "ownership register reached the illegal both-drive code");
            assert (rd_idle || wr_idle)
                else $fatal(1, "RD_N and WR_N intents asserted together");
            assert (rd_idle || !ft_oe_idle)
                else $fatal(1, "RD_N intent asserted without OE_N low");
            assert (wr_idle || !fpga_released)
                else $fatal(1, "WR_N intent asserted without FPGA bus ownership");
            assert (state != S_TX_BURST || !wr_idle)
                else $fatal(1, "WR_N intent high during a transmit burst");
            assert (fpga_released || command_seen)
                else $fatal(1, "FPGA drove the bus before any valid command");
            assert (!(state == S_CMD_EXEC && (hs_state != H_IDLE || resp_req || resp_generating)))
                else $fatal(1, "command executed while a handshake or response was in progress");
            assert (!(state == S_CMD_EXEC && resp_outstanding && !rx_via_stall))
                else $fatal(1, "command read normally while a response was outstanding");
            assert (!(gen_write && gen_is_resp && resp_ready))
                else $fatal(1, "generator wrote the response slot while it was ready");
            assert (!(gen_write && !gen_is_resp && ready[generated_frames[0]]))
                else $fatal(1, "generator wrote a ready DATA slot");
            assert (!(gen_write && state inside {S_TX_SETUP, S_TX_BURST} &&
                      gen_write_addr[11:10] == tx_slot))
                else $fatal(1, "generator wrote the slot being transmitted");
            assert (!(fifo_rd_en && fifo_empty))
                else $fatal(1, "event FIFO read while empty");
            assert (gen_taken <= gen_nrec)
                else $fatal(1, "compact generator took more records than it committed");
            assert (!(gen_state == G_IDLE && cm_phase != 2'd0))
                else $fatal(1, "compact marker split across DATA frames");
            assert (!(hs_req && hs_state != H_REQ))
                else $fatal(1, "controller request high outside H_REQ");
            assert (!(stream_en && !(sstate inside {ST_ARM, ST_RUN})))
                else $fatal(1, "stream_en outside a run");
        end
    end
    always @(negedge ft_launch_clk) begin
        if (!async_safe) begin
            assert (data_t_q === 32'hffff_ffff || oe_q === 1'b1)
                else $fatal(1, "pin registers enable FPGA drive while OE_N is low");
            assert (data_t_q === {32{data_t_q[0]}} && be_t_q === {4{data_t_q[0]}})
                else $fatal(1, "DATA/BE tri-state registers disagree");
        end
    end
`endif
endmodule
