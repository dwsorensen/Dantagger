# Release 6 (`6_tdc`): hardware procedure — the 50 MHz timing experiment

## Read this first: the image and the FT601 clock go together

| FPGA image | FT601 FIFO clock it needs |
|---|---|
| Release 1–5 (`1_tdc` … `5_tdc`) | **66.67 MHz** (what the board has had so far) |
| **Release 6** (`6_tdc`) | **50 MHz** |

Switching between them is **two steps, every time**: load the image *and*
set the FT601's FIFO clock to match (`ftcfg` from Dantagger 0.3.0, below, or
FTDI's FT60X configuration tool on Windows). Either order works.

A mismatched pair is **safe but silent**: the FPGA measures the FT601's clock
and keeps the bus released unless it is the one the image was built for, so
nothing is driven and nothing can be damaged; the board just answers
nothing. How to recognise it:

- **LED1 (FT link up) stays off** with the Ft+ cable in;
- `tdcctl status` / the app's Connect fail with "nothing came back", and the
  message names the FT601's FIFO clock and which releases it suits
  (Dantagger 0.3.0 or newer);
- the connect line shows the clock: `Connected to FT601 … (USB 480 Mb/s,
  FT601 FIFO clock 50 MHz); TDC firmware 0x54440006 (release 6: …)`.

Fix: change the FT601's clock (or load the matching image). Going back to
Release 5: load `5_tdc.bin` **and** set the FT601 back to 66.67 MHz
(`ftcfg ... --fifo-clock 66`).

## What Release 6 is

Release 5 with the FT601 bus at **50 MHz instead of 66.67 MHz**; nothing else
changes (commands, responses, STOP through a stall, RESET_USB, the stall
record). The point: the FT601 interface had only **+0.029 ns** of output
setup margin at 66.67 MHz (and its physical timing is only conditionally
signed off). At 50 MHz the same paths have **+2.962 ns setup and +3.015 ns
hold** (built 2026-12-11; Release 5: +0.029 / +1.019 ns). The FT601-to-FPGA
input paths keep their margins (+0.514 / +0.051 ns): the FT601's
specified data-valid window is fixed relative to its clock edge. **If the stalls stop, or become much rarer, FT601 bus timing was the
cause** (and we then work on getting back to 66.67 or even 100 MHz with
margin). If they continue at the same rate, timing is ruled out.

Costs: the FT601's maximum rate drops by about 25 % (USB 3 ceiling from
~224 MB/s to roughly 170–190 MB/s). At USB 2 (~40 MB/s) nothing changes.

Notes on the FT601 setting: the FT600/FT601 datasheet lists 66 and 100 MHz;
50 MHz is a FIFO-clock option of FTDI's chip configuration (D3XX API,
configuration tool). If the FT601 did not honour it, the FPGA would refuse
the clock (LED1 off): safe, and visible. FTDI's application note AN_370
(the configuration tool): after choosing a value in a drop-down, click it
so it is highlighted before writing, otherwise the configuration does not
change. Change only the FIFO clock; leave the other settings (245 mode, one
channel) as they are.

**Host tools: Dantagger library 0.3.0 and Dantagger-App 0.3.0** (they speak
Releases 1–6 and accept a 66.67 or 50 MHz FT601). On the lab PC:

```sh
cd ~/dws/Dantagger && git pull && python3.10 build.py --install
cd ~/dws/Dantagger-App && git pull && python3.10 build.py --install
```

Python scripts that use Dantagger need the package reinstalled into their
venv (`/path/to/venv/bin/pip install ~/dws/Dantagger/python`).

Everything must work at **USB 2** (480 Mb/s) as well as USB 3.

## Safety

- No pin, I/O standard or bus-behaviour change from Release 5. The FT clock
  supervisor is Release 5's with a different accepted frequency: it releases
  the bus only while the FT clock is classified 50 MHz and the FT MMCM is
  locked; 66.67 MHz and 100 MHz keep the bus released (simulated: the
  testbench presents both and checks that nothing is driven or read).
- Every Release 5 build gate passes, plus two new ones: the FT clock
  constraint and both FT MMCM clocks are 20 ns (launch edge at 5.625 ns), and
  the build values of the FT timers (10 ms, 1 ms, 0.5 s) and of the 50 MHz
  classification window are checked.
- Fallback: `5_tdc.bin` (or `releases/release-4/4_tdc.bin`) **with the FT601
  set back to 66.67 MHz**.

Image: `project_1/build/artifacts/6_tdc.bin` (and `.bit`):

- BIN SHA-256 `43b64584d591e64d9f46bd4686075e1f2ff4cbfe8ae0ef247938ed330c18e630`
- BIT SHA-256 `eda88eb72623b2562712d6375cbd85c6b50fa41c00395915a387e06cfbb273a3`

## 1. Switch to Release 6

1. Keep the Au's own USB-C cable plugged in (as for Releases 4–5).
2. Load the image:

   ```sh
   sha256sum ~/dws/FPGA/TDC_Firmware/project_1/build/artifacts/6_tdc.bin
   alchitry load --flash --board AuV2 --device 0 --bin ~/dws/FPGA/TDC_Firmware/project_1/build/artifacts/6_tdc.bin
   ```

3. Set the FT601's FIFO clock to **50 MHz** with `ftcfg` (Dantagger;
   `build/ftcfg` or, installed, `ftcfg`). It changes only that byte, writes
   once and reads the whole configuration back:

   ```sh
   ftcfg preview --serial 000000000001 --fifo-clock 50 --evidence-dir ~/ftcfg-$(date +%F)
   # check the proposed change is "FIFOClock ... 66.67 MHz -> 50 MHz" only, then run
   # the apply command it prints (it carries the current image's SHA-256 and --confirm-write)
   ```

   The FT601 re-enumerates after the write. Back to 66.67 MHz: the same with
   `--fifo-clock 66`. Done on 2026-12-14 on this machine
   (`results/2026-12-14-release6-hw/`).
4. Check: LED1 on, then

   ```sh
   tdcctl status
   ```

   Expected: `(USB 480 Mb/s, FT601 FIFO clock 50 MHz); TDC firmware
   0x54440006 (release 6: release 5 with the FT601 bus at 50 MHz, ...)`,
   `link stalls: none since the FPGA was configured`.

## 2. Quick function check

`tdcctl reset-usb` once (as Release 5's step 2), then in the app: Connect,
calibrate, a short measurement, stop, start again.

## 3. The experiment: use it as before

Normal measurements, as long as it takes, in the same way that produced the
stalls on Release 5 (2 stalls in a morning at USB 2, another at USB 3 on
2026-12-11; 10-17 min to the first on 2026-12-09). Note the total streaming
time and whether a stall happens.

## 4. If it stalls

As Release 5 (`README_HW_TEST_R5.md` §4): read the LEDs, then **close the app
and run `tdcctl status`** before any reset (it reads what is waiting first;
whether it gets an answer tells host-side from FT601-side), then Reset USB
link. Send the `link stalls:` / `link recovery:` lines. With Release 6 the
stall times are in 20 ns cycles; the host converts them (Dantagger 0.3.0).

## 5. What it tells us

| Observation | Meaning |
|---|---|
| No stall over several times the streaming that stalled Release 5 | FT601 bus timing at 66.67 MHz was the likely cause: next, more margin at 66.67 MHz (or 100 MHz) by design rather than by a slower clock |
| Stalls at about the same rate | Bus timing is not the cause: the FT601 chip, the USB host side or the bus protocol (next: the FPGA flight recorder) |
| Fewer, but some | Timing contributes; both lines continue |

## 6. Going back

Release 5: load `5_tdc.bin` **and** set the FT601's FIFO clock to 66.67 MHz.
