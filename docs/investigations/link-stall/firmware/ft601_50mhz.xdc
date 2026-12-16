# FT601 timing at 50 MHz (release 6; release 5 and earlier: ft601_66mhz.xdc,
# same derivation at 15 ns).  Reference: FT600/FT601 datasheet v1.05,
# Table 4.2 (T1-T4 are absolute ns figures; the datasheet lists 66 and
# 100 MHz FIFO clocks, the D3XX chip configuration also offers 50 MHz).
#
# The provisional external envelope is c,d = 0.0..0.5 ns, where c is the
# FT601-clock-pin to FPGA-port flight time and d is the data/control flight time
# between FPGA and FT601 ports.  FPGA internal/package delay is left to Vivado.
# Ft+ routing is unpublished, so this is exploration rather than physical
# signoff.  See ../Test_project/docs/timing-budget.md for the derivation.

create_clock -period 20.000 -name ft_clk_50mhz \
    -waveform {0.000 10.000} [get_ports ft_clk]
set_clock_uncertainty -setup 0.200 [get_clocks ft_clk_50mhz]
set_clock_uncertainty -hold  0.100 [get_clocks ft_clk_50mhz]

set_clock_groups -asynchronous \
    -group [get_clocks au_clk_100mhz] \
    -group [get_clocks -include_generated_clocks ft_clk_50mhz]

# FT601 outputs: device-plane transition window T2 = 3.5 ns after an edge to
# 20.0 - T1 (3.0) = 17.0 ns.  Translate to the FPGA port with delay =
# device transition + d - c.
set_input_delay -clock ft_clk_50mhz -min 3.000 \
    [get_ports {ft_txe ft_rxf ft_data[*] ft_be[*]}]
set_input_delay -clock ft_clk_50mhz -max 17.500 \
    [get_ports {ft_txe ft_rxf ft_data[*] ft_be[*]}]

# FPGA outputs: at the FT601 pin, 4.8 <= c + x + d <= 20.0 - 1.0.
# The equivalent FPGA-port output delays are (unchanged from 66.67 MHz):
#   max = setup + c_max + d_max = 2.0 ns
#   min = c_min + d_min - hold  = -4.8 ns
# The MMCM launch clock places the falling edge at 5.625 ns relative to the
# external rising edge.  There are deliberately no multicycle or false-path
# exceptions on active bus paths.
set_output_delay -clock ft_clk_50mhz -max  2.000 \
    [get_ports {ft_wr ft_rd ft_oe ft_data[*] ft_be[*]}]
set_output_delay -clock ft_clk_50mhz -min -4.800 \
    [get_ports {ft_wr ft_rd ft_oe ft_data[*] ft_be[*]}]
