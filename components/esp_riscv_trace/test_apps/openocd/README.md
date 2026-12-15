| Supported Targets | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S31 |
| ----------------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | --------- |

# RISC-V Trace OpenOCD Test App

This app tests the RISC-V trace encoder with OpenOCD attached over
USB-Serial-JTAG. The console runs on an external UART.

The firmware runs a branchy workload on every traced core and reads console
commands.

- `panic` calls `abort()`.
- `api_start` prints the result of `esp_riscv_trace_start()` on core 0.
- `status` prints `esp_riscv_trace_get_status()` for every traced core.
- `idle` and `branchy` switch the workload. The idle workload traces below the
  host read rate of a stream, the branchy one far above it. The app starts with
  the branchy workload.
- `stream_start [core_mask]` starts a stream on the cores in `core_mask`, or on
  every traced core, without an OpenOCD session, so the host test acknowledges
  the banks itself.

## Test Configurations

- `ocd`: OpenOCD support with start and stop control. Autostart is off.
- `ocd_autostart`: autostart capture without core dump. OpenOCD can only read
  the trace.

## Tests

`test_riscv_trace_openocd_start_stop` runs a loop capture started and stopped
by `esp riscv_trace` commands, and checks that the app cannot start the
encoder while it runs, that the encoder stays stopped after the stop, and that
the app can start it again. The written `.esptrace` file is parsed on the host.

`test_riscv_trace_openocd_panic` triggers a panic during an OpenOCD loop
capture. The driver finalizes the snapshot before
the debugger halt, and `stop` writes the panic capture at once without running
firmware code. It also checks that the session is released, so a new capture
works after a reset.

`test_riscv_trace_openocd_stream` streams the idle workload with
`esp riscv_trace start stream` and checks that the last epoch of each bank in
the `.esptrace` v2 file holds the data still in that bank after the stop, and
that the stop published the bank in use, which is never full. A
second stream runs the branchy workload and holds off the OpenOCD reads with a
busy `sleep`, so every core waits with both banks full and the stop adds no
bank. The file format and the OpenOCD commands are tested in openocd-esp32.

`test_riscv_trace_openocd_stream_panic` streams core 0 and panics it from the
console. The core runs the command, so it fills a bank and does not wait at the
panic. The file ends with a `PANIC` TERMINAL record after the bank the panic
published.

`test_riscv_trace_openocd_stream_panic_waiting` runs on dual-core targets. The
host test streams core 1 and reads no bank, so core 1 waits with both banks
full while core 0 panics. The panic stops the stream without a new bank and
leaves both banks unchanged.

`test_riscv_trace_openocd_stream_coherence` reads each published bank while the
target runs, halts, reads it again and compares, then acknowledges it after the
resume. It then ends the stream by writing 0 to the session tag, acknowledges
every bank and checks that no core publishes another one.

`test_riscv_trace_openocd_autostart_panic` checks that the firmware reports
start and stop as disabled under autostart. After a panic it dumps the
autostart capture left by the panic, which gives the trace without core dump.

The tests need an OpenOCD build with the `esp riscv_trace` commands. To run
them locally, put that OpenOCD first in `PATH` and set `OPENOCD_SCRIPTS` to its
`tcl` directory.
