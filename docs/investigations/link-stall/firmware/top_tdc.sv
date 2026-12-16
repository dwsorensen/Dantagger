// Release-6 top: TDC firmware (PROTOCOL.md).  Release 6 = release 5 with the
// FT601 bus at 50 MHz (FT601 FIFO clock configured to 50 MHz; a timing
// experiment on the link stall): the FT clock is accepted only when it is
// classified 50 MHz (66.67 and 100 MHz keep the bus released), the FT MMCM
// runs 50 MHz x 16 = 800 MHz, and the launch edge sits mid-window.  The FT
// timers below are in 20 ns cycles.  Nothing else changes.  Release 4 = release 3 plus the
// link-stall indicator (tdc_engine; response fields 113-118 and the stall LED
// display below).  Release 5: STOP gets through a stall (tdc_engine) and the
// host can reset the FT601: RESET_USB toggles usb_reset_toggle, and the
// sequencer below (Au clock, which never stops) releases the FT601 bus, pulses
// FT_RESET_N low for USB_RESET_LOW_CYCLES (10 ms) and keeps the bus released
// a little longer; then the supervisor waits for the FT clock as after an
// unplug.  One reset per request, none within USB_RESET_HOLDOFF_CYCLES (1 s)
// of the last, never on its own.  No other pin, clock or I/O change.
// Stack: Au V2 -> Ft+ -> comparator board -> TDC-GPX2 daughterboard.
//
// FT601 side: as Comparator_Control release 1 and Test_project releases
// 9/10 (release 6: at 50 MHz): the Au-domain bus supervisor releases the
// safety chain only while the FT clock is classified 50 MHz and the MMCM is
// locked, asserts
// it again asynchronously on any loss and recovers automatically; the MMCM is
// held in reset while no FT clock is present; FT_RESET_N is high except for
// a RESET_USB pulse (release 5) and WAKEUP_N high-impedance.  The engine (tdc_engine) drives DATA/BE only to
// answer a CRC-valid host command or to send the DATA of a run.
//
// Comparator board (bank 14) and TMP117 (same I2C bus): board_ctrl inside
// sys_ctrl, as Comparator_Control release 1: SPI outputs are IOB registers
// with the chip selects preset high; the I2C lines are IOBUFs whose data
// input is the constant 0 (pull low or release only).
//
// GPX2 control (bank 35): SSN/SCK/MOSI IOB registers (SSN preset high),
// MISO/INTERRUPT/PARITY inputs; DISABLE and RSTIDX constant 0.
//
// GPX2 LVDS (banks 34 and 14): lvds_phy (LCLKIN tri-stated until the host
// enables it; LCLKIN up to F = 1000 MHz / FAST_DIV, ISERDES capture at 2F
// samples per second) and lvds_rx (in lclk_rx = F/2); events cross to the FT
// domain in an XPM async FIFO.
module top_tdc #(
    parameter integer HEARTBEAT_HALF_CYCLES       = 50_000_000,
    parameter integer RX_TIMEOUT_CYCLES           = 500_000,      // FT cycles (10 ms at 50 MHz)
    parameter integer DAC_CODE_MAX                = 41953,
    parameter integer BOOT_WAIT_CYCLES            = 1_000_000,
    parameter integer SPI_HALF_CYCLES             = 50,
    parameter integer SPI_GAP_CYCLES              = 200,
    parameter integer I2C_Q_CYCLES                = 250,
    parameter integer I2C_TIMEOUT                 = 100_000,
    parameter integer POLL_CYCLES                 = 100_000_000,
    parameter integer GPX_HALF_CYCLES             = 50,
    parameter integer GPX_SSN_HIGH                = 100,
    parameter integer GPX_SSN_EDGE                = 50,
    parameter integer GPX_POR_WAIT                = 100_000,
    parameter integer EVENT_FIFO_DEPTH            = 16384,
    parameter integer FLUSH_CYCLES                = 50_000,       // FT cycles (1 ms)
    parameter integer FAST_DIV                    = 4,     // F = 250 MHz (4) or 200 MHz (5)
    parameter integer TIME_MARK_BITS              = 14,
    parameter integer FT_DIVIDE_BITS              = 20,
    parameter integer FT_100_MIN_INTERVAL_CYCLES = 950_000,
    parameter integer FT_100_MAX_INTERVAL_CYCLES = 1_150_000,
    // Release 6: the accepted profile is 50 MHz: 2^20 FT cycles = 2 097 152 Au
    // cycles (66.67 MHz gives 1 572 864, 40 MHz 2 621 440: both outside).
    parameter integer FT_50_MIN_INTERVAL_CYCLES  = 1_950_000,
    parameter integer FT_50_MAX_INTERVAL_CYCLES  = 2_250_000,
    parameter integer FT_WATCHDOG_CYCLES         = 3_000_000,
    parameter integer STALL_DETECT_CYCLES        = 25_000_000,  // FT cycles (0.5 s)
    // FT601 reset (release 5), Au cycles: bus released first, FT_RESET_N low,
    // bus kept released after it, then no further reset for the holdoff.
    parameter integer USB_RESET_SAFE_CYCLES      = 100_000,      // 1 ms
    parameter integer USB_RESET_LOW_CYCLES       = 1_000_000,    // 10 ms
    parameter integer USB_RESET_RECOVER_CYCLES   = 100_000,      // 1 ms
    parameter integer USB_RESET_HOLDOFF_CYCLES   = 100_000_000   // 1 s
) (
    input  logic        clk,
    input  logic        rst_n,
    output logic [7:0]  led,
    // Ft+ (FT601)
    input  logic        ft_clk,
    input  logic        ft_rxf,
    input  logic        ft_txe,
    output logic        ft_wr,
    output logic        ft_rd,
    output logic        ft_oe,
    output logic        ft_reset,
    output logic        ft_wakeup,
    inout  wire [31:0]  ft_data,
    inout  wire [3:0]   ft_be,
    // Comparator board
    output logic        dac_cs_n,
    output logic        gpio_cs_n,
    output logic        spi_sclk,
    output logic        spi_mosi,
    input  logic        spi_miso,
    inout  wire         i2c_scl,
    inout  wire         i2c_sda,
    // TDC-GPX2 daughterboard
    output logic        gpx_ssn,
    output logic        gpx_sck,
    output logic        gpx_mosi,
    input  logic        gpx_miso,
    input  logic        gpx_interrupt_n,
    input  logic        gpx_parity,
    output logic        gpx_disable,
    output logic        gpx_rstidx,
    input  logic [3:0]  gpx_sdo_p,
    input  logic [3:0]  gpx_sdo_n,
    input  logic [3:0]  gpx_frame_p,
    input  logic [3:0]  gpx_frame_n,
    input  logic        gpx_lclkout_p,
    input  logic        gpx_lclkout_n,
    output logic        gpx_lclkin_p,
    output logic        gpx_lclkin_n
);
    localparam integer FIFO_COUNT_W = $clog2(EVENT_FIFO_DEPTH) + 1;
    // Derived LVDS clocking: lclk_rx = 500 MHz / FAST_DIV.
    localparam integer US_CYCLES    = 500 / FAST_DIV;            // lclk_rx cycles per microsecond
    localparam integer COARSE_PS    = 2_000 * FAST_DIV;          // lclk_rx period
    localparam integer PHASE_STEPS  = 56 * FAST_DIV;             // fine-phase steps per period of F
    localparam integer LCLK_MAX_KHZ = 1_000_000 / FAST_DIV;

    logic reset;
    logic [31:0] heartbeat_count;
    logic heartbeat;
    logic clock_present;
    logic mode_50;      // the identifier's second window (named mode_66 there) holds 50 MHz
    logic mode_100;
    logic clock_fault;
    logic profile_ok;
    logic clock_lost;
    logic safe_request_q;
    logic mmcm_reset;
    (* ASYNC_REG = "TRUE" *) logic [1:0] ft_safe_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] ft_locked_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] led_valid_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] streaming_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] stall_now_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] stall_seen_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] stall_mid_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] stall_resp_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] rxf_now_sync;
    (* ASYNC_REG = "TRUE" *) logic [1:0] usb_req_sync = 2'b00;
    logic usb_req_seen = 1'b0;
    logic usb_reset_toggle;
    typedef enum logic [2:0] {U_IDLE, U_SAFE, U_LOW, U_RECOVER, U_HOLDOFF} ustate_t;
    ustate_t ustate = U_IDLE;
    logic [31:0] ucount = 32'd0;
    logic usb_reset_safe;
    logic ft_reset_q = 1'b1;
    logic async_safe;
    wire ft_capture_mmcm;
    wire ft_launch_mmcm;
    wire ft_feedback;
    wire ft_feedback_buf;
    wire ft_capture_clk;
    wire ft_launch_clk;
    wire ft_locked;

    logic [31:0] ft_data_i;
    logic [3:0]  ft_be_i;
    logic [31:0] ft_data_o;
    logic [3:0]  ft_be_o;
    logic [31:0] ft_data_t;
    logic [3:0]  ft_be_t;
    logic [7:0]  led_user;
    logic        led_valid;
    logic        command_seen;
    logic        streaming;
    logic        stall_now;
    logic        stall_seen;
    logic        stall_mid;
    logic        stall_resp;
    logic        rxf_now;
    logic        stall_display;
    logic [7:0]  led_status;
    logic [7:0]  led_stall;

    // Engine <-> sys_ctrl
    logic          hs_req;
    logic [4:0]    hs_op;
    logic [3:0]    hs_mask;
    logic [255:0]  hs_args;
    logic          hs_ack;
    logic          hs_idle;
    logic [3263:0] sys_res;
    logic          boot_done, board_error, gpx_verified, gpx_error, lclkin_on, tmp_ok;
    logic          scl_rel, sda_rel, scl_in, sda_in;

    // LVDS
    logic          ps_en, ps_incdec, ps_done, lvds_locked, idelay_rdy;
    logic          tx_enable, tx_toggle;
    logic [1:0]    tx_div;
    logic          lclk_rx, rx_rst;
    logic [15:0]   sdo_w, frame_w;
    logic [3:0]    lclkout_w;
    logic [39:0]   tap_value;
    logic          tap_load;
    logic          rxh_req, rxh_ack, rxh_fmt_valid, rxh_ddr;
    logic [1:0]    rxh_cmd, rxh_div;
    logic [3:0]    rxh_bitphase;
    logic [39:0]   rxh_taps;
    logic [4:0]    rxh_ref_bits, rxh_stop_bits;
    logic [26:0]   rxh_window;
    logic [767:0]  rx_lt_flat;
    logic [127:0]  rx_hist_flat;
    logic [26:0]   rx_lt_window;
    logic [31:0]   rx_snap_dropped, rx_snap_struct;
    logic [63:0]   rx_snap_captured;
    logic [15:0]   rx_snap_fifo_max;
    logic          rx_snap_capture_active, rx_snap_window_done;
    logic          stream_en;
    logic [31:0]   run_window;
    logic          capture_active, window_done;

    // Event FIFO
    logic [63:0]   fifo_din, fifo_dout;
    logic          fifo_wr_en, fifo_full, fifo_rd_en, fifo_empty;
    logic [FIFO_COUNT_W-1:0] fifo_wr_count, fifo_rd_count;

    reset_supervisor reset_supervisor_i (
        .clk(clk), .rst_n(rst_n), .reset(reset)
    );

    ft_clock_identifier #(
        .DIVIDE_BITS(FT_DIVIDE_BITS),
        .MODE_100_MIN_INTERVAL_CYCLES(FT_100_MIN_INTERVAL_CYCLES),
        .MODE_100_MAX_INTERVAL_CYCLES(FT_100_MAX_INTERVAL_CYCLES),
        .MODE_66_MIN_INTERVAL_CYCLES(FT_50_MIN_INTERVAL_CYCLES),
        .MODE_66_MAX_INTERVAL_CYCLES(FT_50_MAX_INTERVAL_CYCLES),
        .WATCHDOG_CYCLES(FT_WATCHDOG_CYCLES)
    ) ft_clock_identifier_i (
        .au_clk(clk), .ft_clk(ft_clk), .reset(reset),
        .clock_present(clock_present), .mode_66(mode_50),
        .mode_100(mode_100), .fault(clock_fault)
    );

    always_ff @(posedge clk) begin
        if (reset) begin
            heartbeat_count <= 32'd0;
            heartbeat       <= 1'b0;
        end else if (heartbeat_count == HEARTBEAT_HALF_CYCLES - 1) begin
            heartbeat_count <= 32'd0;
            heartbeat       <= !heartbeat;
        end else begin
            heartbeat_count <= heartbeat_count + 1'b1;
        end
    end

    // Bus supervisor: the safety chain is released only while the FT clock
    // is present, classified as 50 MHz and the MMCM is locked.  Any loss
    // asserts it again and sets the sticky clock_lost report bit.
    assign profile_ok = clock_present && mode_50 && !mode_100 && !clock_fault &&
                        ft_locked_sync[1];

    always_ff @(posedge clk or posedge reset) begin
        if (reset) begin
            safe_request_q <= 1'b1;
            clock_lost     <= 1'b0;
            ft_locked_sync <= 2'b00;
            mmcm_reset     <= 1'b1;
        end else begin
            ft_locked_sync <= {ft_locked_sync[0], ft_locked};
            safe_request_q <= !profile_ok || usb_reset_safe;
            mmcm_reset     <= !clock_present;
            if (!safe_request_q && !profile_ok)
                clock_lost <= 1'b1;
        end
    end

    // Assertion follows the Au-domain supervisor asynchronously; release is
    // synchronized to two compensated FT capture-clock rising edges.
    always_ff @(posedge ft_capture_clk or posedge safe_request_q) begin
        if (safe_request_q)
            ft_safe_sync <= 2'b11;
        else
            ft_safe_sync <= {ft_safe_sync[0], 1'b0};
    end
    assign async_safe = ft_safe_sync[1];

    // 50 MHz * 16 = 800 MHz is inside the 7-series MMCM VCO range. CLKOUT0 is
    // aligned to the connector edge for rising-edge acceptance. CLKOUT1 is
    // advanced 4.375 ns (-78.75 degrees, a legal 2.8125-degree step for
    // divide-by-16) so its falling edge launches at 5.625 ns: release 5's
    // routed output window (+0.029 ns setup, +1.019 ns hold at 3.594 ns in a
    // 15 ns period) becomes about +3 ns on both sides in 20 ns, and the
    // capture-to-launch path gains 2 ns.
    MMCME2_BASE #(
        .BANDWIDTH("OPTIMIZED"),
        .CLKFBOUT_MULT_F(16.000), .DIVCLK_DIVIDE(1),
        .CLKIN1_PERIOD(20.000),
        .CLKOUT0_DIVIDE_F(16.000), .CLKOUT0_PHASE(0.000),
        .CLKOUT1_DIVIDE(16), .CLKOUT1_PHASE(-78.750),
        .STARTUP_WAIT("FALSE")
    ) ft_clock_mmcm (
        .CLKIN1(ft_clk), .CLKFBIN(ft_feedback_buf),
        .RST(mmcm_reset), .PWRDWN(1'b0),
        .CLKFBOUT(ft_feedback), .CLKFBOUTB(),
        .CLKOUT0(ft_capture_mmcm), .CLKOUT0B(),
        .CLKOUT1(ft_launch_mmcm), .CLKOUT1B(),
        .CLKOUT2(), .CLKOUT2B(), .CLKOUT3(), .CLKOUT3B(),
        .CLKOUT4(), .CLKOUT5(), .CLKOUT6(), .LOCKED(ft_locked)
    );
    BUFG ft_feedback_buffer (.I(ft_feedback), .O(ft_feedback_buf));
    BUFG ft_capture_buffer  (.I(ft_capture_mmcm), .O(ft_capture_clk));
    BUFG ft_launch_buffer   (.I(ft_launch_mmcm), .O(ft_launch_clk));

    tdc_engine #(
        .RX_TIMEOUT_CYCLES(RX_TIMEOUT_CYCLES),
        .FLUSH_CYCLES(FLUSH_CYCLES),
        .DAC_CODE_MAX(DAC_CODE_MAX),
        .FIFO_COUNT_W(FIFO_COUNT_W),
        .LCLK_MAX_KHZ(LCLK_MAX_KHZ), .COARSE_PS(COARSE_PS), .PHASE_STEPS(PHASE_STEPS),
        .STALL_DETECT_CYCLES(STALL_DETECT_CYCLES)
    ) engine_i (
        .ft_capture_clk(ft_capture_clk), .ft_launch_clk(ft_launch_clk),
        .async_safe(async_safe), .clock_lost(clock_lost),
        .ft_txe_n(ft_txe), .ft_rxf_n(ft_rxf),
        .ft_data_i(ft_data_i), .ft_be_i(ft_be_i),
        .ft_wr_n(ft_wr), .ft_rd_n(ft_rd), .ft_oe_n(ft_oe),
        .ft_data_o(ft_data_o), .ft_be_o(ft_be_o),
        .ft_data_t(ft_data_t), .ft_be_t(ft_be_t),
        .led_user(led_user), .led_valid(led_valid),
        .command_seen(command_seen), .streaming(streaming),
        .stall_now(stall_now), .stall_seen(stall_seen), .stall_mid(stall_mid),
        .stall_resp(stall_resp), .rxf_now(rxf_now),
        .usb_reset_toggle(usb_reset_toggle),
        .hs_req(hs_req), .hs_op(hs_op), .hs_mask(hs_mask), .hs_args(hs_args),
        .hs_ack(hs_ack), .hs_idle(hs_idle), .sys_res(sys_res),
        .fifo_dout(fifo_dout), .fifo_empty(fifo_empty), .fifo_rd_count(fifo_rd_count),
        .fifo_rd_en(fifo_rd_en),
        .stream_en(stream_en), .run_window(run_window),
        .capture_active(capture_active), .window_done(window_done)
    );

    sys_ctrl #(
        .BOOT_WAIT_CYCLES(BOOT_WAIT_CYCLES), .SPI_HALF_CYCLES(SPI_HALF_CYCLES),
        .SPI_GAP_CYCLES(SPI_GAP_CYCLES), .I2C_Q_CYCLES(I2C_Q_CYCLES), .I2C_TIMEOUT(I2C_TIMEOUT),
        .POLL_CYCLES(POLL_CYCLES), .GPX_HALF_CYCLES(GPX_HALF_CYCLES), .GPX_SSN_HIGH(GPX_SSN_HIGH),
        .GPX_SSN_EDGE(GPX_SSN_EDGE), .GPX_POR_WAIT(GPX_POR_WAIT), .PHASE_STEPS(PHASE_STEPS)
    ) sys_i (
        .clk(clk), .reset(reset),
        .req_async(hs_req), .op_async(hs_op), .mask_async(hs_mask), .args_async(hs_args),
        .ack(hs_ack), .idle(hs_idle), .res_flat(sys_res),
        .boot_done(boot_done), .board_error(board_error), .gpx_verified(gpx_verified),
        .gpx_error(gpx_error), .lclkin_on(lclkin_on), .tmp_ok(tmp_ok),
        .sclk_pin(spi_sclk), .mosi_pin(spi_mosi), .dac_cs_n_pin(dac_cs_n),
        .gpio_cs_n_pin(gpio_cs_n), .miso_pin(spi_miso),
        .scl_rel(scl_rel), .sda_rel(sda_rel), .scl_in(scl_in), .sda_in(sda_in),
        .gpx_ssn_pin(gpx_ssn), .gpx_sck_pin(gpx_sck), .gpx_mosi_pin(gpx_mosi),
        .gpx_miso_pin(gpx_miso), .gpx_int_n_pin(gpx_interrupt_n), .gpx_parity_pin(gpx_parity),
        .ps_en(ps_en), .ps_incdec(ps_incdec), .ps_done(ps_done),
        .lvds_locked_async(lvds_locked), .idelay_rdy_async(idelay_rdy),
        .tx_enable(tx_enable), .tx_div(tx_div), .tx_toggle(tx_toggle),
        .rxh_req(rxh_req), .rxh_cmd(rxh_cmd), .rxh_div(rxh_div), .rxh_bitphase(rxh_bitphase),
        .rxh_taps(rxh_taps), .rxh_ref_bits(rxh_ref_bits), .rxh_stop_bits(rxh_stop_bits),
        .rxh_fmt_valid(rxh_fmt_valid), .rxh_ddr(rxh_ddr), .rxh_window(rxh_window),
        .rxh_ack_async(rxh_ack),
        .rx_lt_flat(rx_lt_flat), .rx_hist_flat(rx_hist_flat), .rx_lt_window(rx_lt_window),
        .rx_snap_dropped(rx_snap_dropped), .rx_snap_captured(rx_snap_captured),
        .rx_snap_struct(rx_snap_struct), .rx_snap_fifo_max(rx_snap_fifo_max),
        .rx_snap_capture_active(rx_snap_capture_active), .rx_snap_window_done(rx_snap_window_done)
    );

    lvds_phy #(.FAST_DIV(FAST_DIV)) lvds_phy_i (
        .clk(clk), .reset(reset),
        .ps_en(ps_en), .ps_incdec(ps_incdec), .ps_done(ps_done),
        .locked(lvds_locked), .idelay_rdy(idelay_rdy),
        .tx_enable(tx_enable), .tx_div(tx_div), .tx_toggle(tx_toggle),
        .lclk_rx(lclk_rx), .rx_rst(rx_rst),
        .sdo_w(sdo_w), .frame_w(frame_w), .lclkout_w(lclkout_w),
        .tap_value(tap_value), .tap_load(tap_load),
        .sdo_p(gpx_sdo_p), .sdo_n(gpx_sdo_n), .frame_p(gpx_frame_p), .frame_n(gpx_frame_n),
        .lclkout_p(gpx_lclkout_p), .lclkout_n(gpx_lclkout_n),
        .lclkin_p(gpx_lclkin_p), .lclkin_n(gpx_lclkin_n)
    );

    lvds_rx #(
        .US_CYCLES(US_CYCLES), .TIME_MARK_BITS(TIME_MARK_BITS), .FIFO_COUNT_W(FIFO_COUNT_W)
    ) lvds_rx_i (
        .clk(lclk_rx), .rst(rx_rst),
        .sdo_w(sdo_w), .frame_w(frame_w), .lclkout_w(lclkout_w),
        .tap_value(tap_value), .tap_load(tap_load),
        .req_async(rxh_req), .cmd_async(rxh_cmd), .div_async(rxh_div),
        .bitphase_async(rxh_bitphase), .taps_async(rxh_taps), .ref_bits_async(rxh_ref_bits),
        .stop_bits_async(rxh_stop_bits), .fmt_valid_async(rxh_fmt_valid), .ddr_async(rxh_ddr),
        .window_async(rxh_window), .ack(rxh_ack),
        .lt_flat(rx_lt_flat), .hist_flat(rx_hist_flat), .lt_window(rx_lt_window),
        .snap_dropped(rx_snap_dropped), .snap_captured(rx_snap_captured),
        .snap_struct(rx_snap_struct), .snap_fifo_max(rx_snap_fifo_max),
        .snap_capture_active(rx_snap_capture_active), .snap_window_done(rx_snap_window_done),
        .stream_en_async(stream_en), .run_window_async(run_window),
        .capture_active(capture_active), .window_done(window_done),
        .fifo_din(fifo_din), .fifo_wr_en(fifo_wr_en), .fifo_full(fifo_full),
        .fifo_wr_count(fifo_wr_count)
    );

    // Event FIFO: lclk_rx -> FT capture clock, first-word fall-through.  No
    // reset: the FIFO starts empty from configuration (every XPM register has
    // an initial value), and the engine discards stale records at each START.
    xpm_fifo_async #(
        .FIFO_MEMORY_TYPE("block"), .ECC_MODE("no_ecc"), .RELATED_CLOCKS(0),
        .FIFO_WRITE_DEPTH(EVENT_FIFO_DEPTH), .WRITE_DATA_WIDTH(64),
        .WR_DATA_COUNT_WIDTH(FIFO_COUNT_W), .PROG_FULL_THRESH(10), .FULL_RESET_VALUE(0),
        .USE_ADV_FEATURES("1404"), .READ_MODE("fwft"), .FIFO_READ_LATENCY(0),
        .READ_DATA_WIDTH(64), .RD_DATA_COUNT_WIDTH(FIFO_COUNT_W), .PROG_EMPTY_THRESH(10),
        .DOUT_RESET_VALUE("0"), .CDC_SYNC_STAGES(2), .WAKEUP_TIME(0), .SIM_ASSERT_CHK(0)
    ) event_fifo (
        .sleep(1'b0), .rst(1'b0),
        .wr_clk(lclk_rx), .wr_en(fifo_wr_en), .din(fifo_din), .full(fifo_full),
        .prog_full(), .wr_data_count(fifo_wr_count), .overflow(), .wr_rst_busy(),
        .almost_full(), .wr_ack(),
        .rd_clk(ft_capture_clk), .rd_en(fifo_rd_en), .dout(fifo_dout), .empty(fifo_empty),
        .prog_empty(), .rd_data_count(fifo_rd_count), .underflow(), .rd_rst_busy(),
        .almost_empty(), .data_valid(),
        .injectsbiterr(1'b0), .injectdbiterr(1'b0), .sbiterr(), .dbiterr()
    );

    // Open-drain I2C: data input tied low, only the tri-state control moves.
    IOBUF i2c_scl_io (.I(1'b0), .T(scl_rel), .O(scl_in), .IO(i2c_scl));
    IOBUF i2c_sda_io (.I(1'b0), .T(sda_rel), .O(sda_in), .IO(i2c_sda));

    genvar pin_i;
    generate
        for (pin_i = 0; pin_i < 32; pin_i = pin_i + 1) begin : data_iobuf
            IOBUF data_io (
                .I(ft_data_o[pin_i]), .T(ft_data_t[pin_i]),
                .O(ft_data_i[pin_i]), .IO(ft_data[pin_i])
            );
        end
        for (pin_i = 0; pin_i < 4; pin_i = pin_i + 1) begin : be_iobuf
            IOBUF be_io (
                .I(ft_be_o[pin_i]), .T(ft_be_t[pin_i]),
                .O(ft_be_i[pin_i]), .IO(ft_be[pin_i])
            );
        end
    endgenerate

    // FT601 reset sequencer (release 5).  The request toggle comes from the FT
    // domain; requests while a sequence or its holdoff runs are ignored.  The
    // bus supervisor holds the safety chain while the bus must stay released
    // (usb_reset_safe), so the FT clock stopping during the reset never sets
    // clock_lost.  The reset button ends a sequence with FT_RESET_N high.
    initial begin
        if (USB_RESET_SAFE_CYCLES < 2 || USB_RESET_LOW_CYCLES < 2 || USB_RESET_RECOVER_CYCLES < 2 ||
            USB_RESET_HOLDOFF_CYCLES < 2)
            $error("USB_RESET_* cycle counts must be >= 2");
    end
    always_ff @(posedge clk) begin
        usb_req_sync <= {usb_req_sync[0], usb_reset_toggle};
        usb_req_seen <= usb_req_sync[1];
        if (reset) begin
            ustate     <= U_IDLE;
            ucount     <= 32'd0;
            ft_reset_q <= 1'b1;
        end else begin
            case (ustate)
                U_IDLE: begin
                    ucount <= 32'd0;
                    if (usb_req_sync[1] != usb_req_seen)
                        ustate <= U_SAFE;
                end
                U_SAFE: begin
                    if (ucount == 32'(USB_RESET_SAFE_CYCLES - 1)) begin
                        ucount     <= 32'd0;
                        ft_reset_q <= 1'b0;
                        ustate     <= U_LOW;
                    end else begin
                        ucount <= ucount + 32'd1;
                    end
                end
                U_LOW: begin
                    if (ucount == 32'(USB_RESET_LOW_CYCLES - 1)) begin
                        ucount     <= 32'd0;
                        ft_reset_q <= 1'b1;
                        ustate     <= U_RECOVER;
                    end else begin
                        ucount <= ucount + 32'd1;
                    end
                end
                U_RECOVER: begin
                    if (ucount == 32'(USB_RESET_RECOVER_CYCLES - 1)) begin
                        ucount <= 32'd0;
                        ustate <= U_HOLDOFF;
                    end else begin
                        ucount <= ucount + 32'd1;
                    end
                end
                U_HOLDOFF: begin
                    if (ucount == 32'(USB_RESET_HOLDOFF_CYCLES - 1))
                        ustate <= U_IDLE;
                    else
                        ucount <= ucount + 32'd1;
                end
                default: ustate <= U_IDLE;
            endcase
        end
    end
    assign usb_reset_safe = ustate == U_SAFE || ustate == U_LOW || ustate == U_RECOVER;
    assign ft_reset    = ft_reset_q;
    assign ft_wakeup   = 1'bz;
    assign gpx_disable = 1'b0;
    assign gpx_rstidx  = 1'b0;

    always_ff @(posedge clk or posedge reset) begin
        if (reset) begin
            led_valid_sync  <= 2'b00;
            streaming_sync  <= 2'b00;
            stall_now_sync  <= 2'b00;
            stall_seen_sync <= 2'b00;
            stall_mid_sync  <= 2'b00;
            stall_resp_sync <= 2'b00;
            rxf_now_sync    <= 2'b00;
        end else begin
            led_valid_sync  <= {led_valid_sync[0], led_valid};
            streaming_sync  <= {streaming_sync[0], streaming};
            stall_now_sync  <= {stall_now_sync[0], stall_now};
            stall_seen_sync <= {stall_seen_sync[0], stall_seen};
            stall_mid_sync  <= {stall_mid_sync[0], stall_mid};
            stall_resp_sync <= {stall_resp_sync[0], stall_resp};
            rxf_now_sync    <= {rxf_now_sync[0], rxf_now};
        end
    end

    // LEDs (diagnostic outputs, false-pathed; see constraints).  Once the host
    // has set a pattern and the link is up, the LEDs show that pattern (an
    // FT-domain register straight to the pins).  Otherwise they show status:
    // LED0 heartbeat, LED1 FT link up, LED2 board boot done, LED3 GPX2
    // verified, LED4 LCLKIN enabled, LED5 streaming, LED6 TMP117 OK, LED7 FT
    // link lost, a board error, a failed GPX2 operation or a link stall since
    // reset.
    // The streaming flag comes from the FT domain, which stops with its clock:
    // it counts only while the link is up.
    assign led_status = {clock_lost || board_error || gpx_error || (stall_seen_sync[1] && !safe_request_q),
                         tmp_ok, streaming_sync[1] && !safe_request_q,
                         lclkin_on, gpx_verified, boot_done, !safe_request_q, heartbeat};

    // Stall display (release 4, PROTOCOL.md 5), over the host pattern and the
    // status while a link stall lasts: LED7 blinks opposite LED0; LED2 the
    // stalled frame is part sent; LED3 it is a RESPONSE (else DATA); LED6 the
    // host has data waiting (RXF_N low); LED1, LED4, LED5 as in the status.
    assign stall_display = stall_now_sync[1] && !safe_request_q;
    assign led_stall = {!heartbeat, rxf_now_sync[1], streaming_sync[1], lclkin_on,
                        stall_resp_sync[1], stall_mid_sync[1], 1'b1, heartbeat};

    always_comb begin
        if (reset)
            led = 8'h00;
        else if (stall_display)
            led = led_stall;
        else if (!safe_request_q && led_valid_sync[1])
            led = led_user;
        else
            led = led_status;
    end
endmodule
