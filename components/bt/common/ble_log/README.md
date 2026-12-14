# BLE Log

BLE Log is an asynchronous binary logging transport for Bluetooth controller,
Host HCI, application, and compressed logs.

## Configure and record

In an ESP-IDF terminal, run the command for the task from the Bluetooth project directory:

- `idf.py ble-log-config-assistant` opens the Configuration Assistant for the current project.
- `idf.py ble-log-console` opens BLE Log Console to record from a device.

Each command checks the tool's stable release, downloads it into the project root if needed,
and starts the verified executable. The terminal shows download progress, version and file path.
Supported hosts are Windows x64 and Ubuntu x86-64.

Stable releases: [Configuration Assistant](https://github.com/espressif/esp-ble-tools/releases/tag/ble_log_config_assistant_stable)
and [BLE Log Console](https://github.com/espressif/esp-ble-tools/releases/tag/ble_log_console_stable).
For manual configuration, see [USB OTG](#usb-transport) or [USB Serial/JTAG](#console-and-other-fifo-owners).

## Architecture

```mermaid
flowchart TD
    A[Public and LL writers] --> P[Unified bitmap pool]
    C[Compression encoder] --> P
    S[Internal snapshot] --> I[Fixed internal transport]
    R[UART0 redirection] --> D[Redirection transports]
    P --> Q[Runtime queue]
    I --> Q
    D --> Q
    Q --> X[Peripheral output]
```

The shared pool contains `CONFIG_BLE_LOG_POOL_TRANS_CNT` transports. The last
`CONFIG_BLE_LOG_POOL_NON_YIELD_RESERVE_CNT` transports are reserved for ISR and
other contexts that cannot yield. Ordinary yieldable task writers, from the
public API and claims to the controller LL task, wait for a shared transport
unless a claim explicitly opts out. Writers on the shared ESP Timer task never
wait for a transport: its callbacks must return so dispatch can progress.
While yieldable, they use shared transports only; ISR and critical-section
writers retain reserve access and fail-fast behavior.

The Internal Snapshot and UART0 redirection transports are not members of the
bitmap pool.

`ble_log_sync` owns clock sampling and optional external markers. Runtime
schedules periodic work; LBM allocates snapshot IDs and transports, then uses
the sync sampling result to assemble each snapshot.

Periodic flushing scans the whole bounded pool, not just OPEN bitmap hints:
writers temporarily remove their hints while writing or holding a claim. A
failed try-lock leaves `pending_seal`; the next claim seals the old buffer
before appending, or a later periodic scan seals it when unlocked. This is a
deferred request, not a snapshot barrier. Seal and recycle clear the flag,
but a delayed flusher can set it afterwards; an extra early partial seal is
allowed. Full flush/deinit retain OPEN-only scans after writers drain.

FREE acquisition requires the lock, FREE state, and atomically removing an
actually published FREE bit. A cached candidate alone cannot bypass the
recycler's state-to-bitmap publication window. UART0 periodic flushing is
independent of producer enable: disable stops new writes, not cached output.

## Runtime dispatch

Sealed transports enter one bounded queue, drained by one of two dispatch
paths:

- Non-USB backends (SPI, UART, test) use a one-shot ESP Timer deferral. The
  first submission anchors the deadline at 1 ms; later submissions do not move
  it. Each callback drains the queue depth captured at entry and schedules
  another fixed defer only for arrivals left behind, so it does not
  continuously monopolize the shared ESP Timer task.
- Copy-FIFO builds (TinyUSB CDC and USB Serial/JTAG) drain the queue from a
  dedicated task that blocks on it: the 1 ms defer cadence caps throughput
  well below the USB bulk endpoint (see `CONFIG_BLE_LOG_PRPH_COPY_FIFO`).
  Deinit stops that task through the gate it
  already owns: it closes `rt_inited` and posts a NULL stop token, which that
  one receive reads as "stop"; the queue reserves a slot for the token, so the
  post never waits for room. The task then recycles what the closed gate left
  queued and acknowledges the stop. A token rather than a task-abort poke,
  because the task can be blocked inside its dispatch call, where cancelling
  the wait would also cancel one of TinyUSB's own mutex takes. Only after that
  ack *and* the task's own suspend is the task deleted, so teardown can never
  abort a dispatch call in flight. The suspend is waited
  for as well because the ack arrives earlier: between the two, deleting the
  handle would hand a still-running task to the kernel's terminated-task
  cleanup, which then never frees its TCB and stack. Both waits share one
  bounded budget; exceeding it logs an error and trips the teardown
  assertion.

## Version 8 frame

All multi-byte fields use the target's little-endian representation.

```text
offset  size  field
0       2     payload length
2       4     frame_meta
6       N     payload
6 + N   4     checksum
```

`frame_meta` is:

```text
bits 0..7    source
bits 8..31   sequence number, low 24 bits
```

The checksum is `ble_log_fast_checksum()` over the six-byte header and exactly
`payload length` bytes. It excludes the checksum field and peripheral-only DMA
padding.

Core frame payloads follow the writer entry point, not a single rule:

- Public write / claim path (`write_hex`, compressed encoder): the API
  prepends a `[4-byte low32 esp_timer_get_time() microseconds]` before
  the source payload. The timestamp is captured at API entry before any
  pool mutex wait. It wraps approximately every 71.6 minutes and must be
  unwrapped modulo 2^32 by the receiver.
- LL callback path (`write_hex_ll`, covering the LL_TASK / LL_HCI /
  LL_ISR sources): controller payloads are forwarded raw, with no ESP
  timestamp prefix — the on-wire layout is exactly what the controller
  handed over.

UART0 redirection payload is likewise the raw console stream with no
timestamp prefix: the redirection stream keeps its own frame sequence, and
its receiver-side arrival time (aggregation delay bounded by the periodic
redirection flush) is the alignment reference against the core timeline.

### Sources

The public `ble_log_src_t` ABI is frozen and its values are the on-wire
source IDs of protocol v8 frames:

```text
0  INTERNAL
1  CUSTOM
2  LL_TASK
3  LL_HCI
4  LL_ISR
5  HOST
6  HCI
7  ENCODE
8  REDIR extension
```

Core log sources (`CUSTOM` through `ENCODE`) and Internal Snapshots share one
24-bit Global SN. Core logs consume it after entry validation and gate acceptance,
before buffer contention; lost log attempts leave gaps accounted for by
`lost_frame_cnt`. Snapshots consume it only after acquiring their dedicated
transport, when assembling the frame. Busy/skipped snapshots do not consume a
Global SN and are not included in `lost_frame_cnt`.
Snapshots also carry a separate 24-bit `anchor_count` in their payload:
only snapshot attempts advance this counter, including skipped snapshots.
The periodic task-binding broadcast and REDIR console stream retain their
own separate header sequences (gaps count skipped binding windows or dropped
console batches). `ble_log_init()` resets all sequences and the anchor counter,
and its required `INIT` snapshot starts a new
receiver epoch. They remain continuous through `FLUSH` within that epoch.
Callers must not write until `ble_log_init()` returns, so the `INIT`
snapshot is submitted first.

`CONFIG_BLE_LOG_HCI_LOG_ENABLED` controls HCI logging. Bluedroid and legacy
VHCI NimBLE retain Host-side capture and suppress duplicate Controller HCI
records. Other configurations, including non-legacy NimBLE, retain Controller
HCI records through the LL callback (requires `CONFIG_BLE_LOG_LL_ENABLED`).
Controller flags preserve their source mapping: `HCI` to `LL_HCI` and
`HCI_UPSTREAM` to `HCI`, with ISR precedence. Controller payloads are forwarded
unchanged. Host-side capture retains its direction bit in HCI payload byte 0
bit 7. Disabling HCI logging suppresses records from both capture paths.

## Internal Snapshot

All BLE Log-owned internal information is emitted as fixed-layout frames
from dedicated transports: the snapshot frame is 179 logical bytes on its
180-byte aligned transport, and the periodic task-binding broadcast has its own
transport sized to the registry (one full binding frame per window;
`CONFIG_BLE_LOG_TASK_ID_MAX` entries of 19 bytes plus a timestamp).

The snapshot contains:

- reason flags (`INIT`, `PERIODIC`, `FLUSH`, `TS_VALID`);
- a 24-bit little-endian `anchor_count` (three bytes), immediately after the reason flags;
- the complete 58-byte build, library, chip, and protocol version block;
- the LC clock, ESP Timer, and FreeRTOS tick samples captured together with
  the GPIO sync level;
- pool count, reserve count, current inflight count, and inflight peak;
- compact statistics for `CUSTOM` through `ENCODE` (one slot per public
  source in that range, `HOST` included).

The periodic snapshot is an always-on system behavior from initialization
until deinitialization. It cannot be stopped by the TS sync IO control API.
A skipped periodic snapshot advances only the anchor count, not the Global SN.
Anchor counts start at zero for INIT, also advance for FLUSH, and wrap modulo
2^24 on the wire (the atomic runtime counter remains uint32_t).
A gap between anchor counts identifies missed snapshot attempts without
mistaking intervening ordinary logs for missed snapshots.

Each source statistic contains only:

```c
uint32_t written_frame_cnt;
uint32_t lost_frame_cnt;
uint32_t written_bytes_cnt;
```

Successful counts are incremented only after a complete frame is committed to
a transport; they do not imply confirmed physical TX. `written_bytes_cnt`
counts the full logical frame (six-byte header, payload including any timestamp
prefix, and four-byte checksum), excluding peripheral DMA padding. Rejected or
aborted writes do not add bytes; there is no lost-byte counter. Internal and
REDIR frames are not included in these per-core-source byte counters. All three
counters are uint32 values and wrap modulo 2^32.
Core counts and the pool peak restart after a completed FLUSH; the Global SN
and anchor count remain continuous. A busy periodic Internal
transport is never overwritten; that snapshot is skipped and counted. Required
INIT and FLUSH snapshots use a bounded task-context wait.

The protocol version remains v8 despite the changed snapshot payload layout and
header sequence semantics. Receivers must be updated together with the producer;
the version byte alone cannot distinguish the old and new layouts.
The snapshot remains a sampling point,
not a confirmed TX boundary: periodic OPEN flushing is best-effort, statistics
are sampled individually while writers can run, and Global SN allocation order
is not submission order. Neither deferred sealing nor the anchor count makes
snapshot differences an exact SN-interval accounting boundary.

## Public API

```c
bool ble_log_init(void);
void ble_log_deinit(void);
bool ble_log_enable(bool enable);
void ble_log_pause(void);
void ble_log_flush(void);
bool ble_log_write_hex(ble_log_src_t source, const uint8_t *data, size_t len);
uint8_t *ble_log_claim(ble_log_src_t source, size_t maximum,
                       uint32_t *handle, bool wait_for_transport);
void ble_log_commit(uint32_t handle, size_t actual_len);
void ble_log_write_hex_ll(uint32_t len, const uint8_t *data,
                          uint32_t append_len, const uint8_t *append,
                          uint32_t flags);
bool ble_log_ts_sync_io_toggle_enable(bool enable);
bool ble_log_sync_enable(bool enable);  /* compatibility shim */
```

`ble_log_enable(false)` stops new public log writes, but does not stop periodic
system output. Buffered logs continue to be flushed so partially filled buffers
do not retain old data indefinitely. Periodic snapshots and task-binding
broadcasts also continue, keeping clock samples, diagnostic statistics and task
mappings available while business logging is paused. External sync markers,
when configured and available, follow the periodic snapshots and remain active
until deinitialization.

When `CONFIG_BLE_LOG_TS_SYNC_TOGGLE_IO_ENABLED` is enabled, set
`CONFIG_BLE_LOG_SYNC_IO_NUM` to the sync output GPIO. Output starts at BLE Log
initialization and stops at deinitialization, independently of
`ble_log_enable()`. UART1 is reserved for sync and must not be used by the
console, log transport or application. UART0 remains available to the console.

If sync initialization fails, BLE Log continues logging and producing periodic
clock snapshots without external markers (`io_level` is zero). A `BLE-Log-Sync`
error identifies the cause: an invalid GPIO, UART1 occupied by the console,
log transport or an installed driver, or a failed driver/GPIO operation with
its error code. A `BLE-Log` warning confirms that external sync is unavailable.
Free UART1 or correct the reported configuration/resource error, then
deinitialize and initialize BLE Log again to retry sync initialization.

`io_level` records the sampled pin level, or zero when sync is unavailable.
Sampling after falling T0 also records zero; this field does not indicate
whether a complete external marker was emitted.

`ble_log_ts_sync_io_toggle_enable()` and its compatibility name
`ble_log_sync_enable()` ignore their argument and return whether BLE Log is
initialized; they do not start or stop sync output.

### Sync wire format

The pin idles high. Each marker consists of a GPIO falling edge (T0), a low
BREAK, a high separator, and seven non-inverted UART bytes at **1 Mbaud, 8N1**:

```text
high >= 64 us | GPIO falling T0 | high >= 2 us | 7 UART bytes | high idle
             | low >= 12 us    | separator    | 70 us total  |
             | BREAK + sample |              | count + ESP  |
```

UART1 drives the pin throughout. TX inversion produces T0, followed by LC,
ESP and OS clock sampling in the same critical section. Normal TX polarity
is restored outside that section before sending the label. T0 is the start
of BREAK, not the first UART payload start bit. BREAK and separator durations
may be extended by scheduling.

| Byte offsets | Value | Encoding |
| --- | --- | --- |
| 0..2 | Snapshot `anchor_count` | 24-bit little-endian |
| 3..6 | The same snapshot's raw `esp_ts` | 32-bit little-endian, microseconds |

Count `0x123456` and ESP time `0x78563412` produce `56 34 12 12 34 56 78`.
There is no header or CRC. The snapshot payload layout is unchanged.

Only periodic snapshots emit markers, after acquiring their transport and
count. INIT and FLUSH do not. A skipped marker leaves ordinary sampling intact;
a failed label send after T0 preserves the original sample.

### Decoding and channel matching

- Find high idle >=64 us followed by falling T0, continuous low BREAK >=12 us,
  and high separator >=2 us. Decode exactly seven consecutive 8N1 bytes at
  1 Mbaud, checking start/stop bits and byte spacing. Emit
  `(T0, count24, esp_ts32)`.
- Discard incomplete or malformed groups and isolated BREAKs. Do not join them
  to a later marker's payload. A separator >=64 us is ambiguous and must not
  be paired without additional evidence. A capture starting inside a group
  waits for the next complete marker; a reset pulse alone is not a label.
- Match `(count24, esp_ts32)` against periodic snapshots to associate a channel
  with a device's log. Confirm with multiple matches, then use the full
  snapshot clocks for synchronization. Compare raw 32-bit ESP time, which
  wraps every 2^32 us, rather than an unwrapped timestamp. If more than one
  device or restart period matches, retain the ambiguity until further
  records resolve it.

For a generic UART decoder, select 1 Mbaud, 8N1, no inversion. BREAK may appear
as a framing error or an extra zero byte; it is not part of the seven-byte
payload.

### Flush and record writes

In the current IDF build, the only production caller of `ble_log_flush()` is
`ble_log_shutdown_handler()` during restart. Normal logging and controller
disable/deinit do not call it. Test applications also call it directly to verify
buffered output; those calls must run in a caller-owned FreeRTOS task, never an
ISR, critical section, or the shared ESP Timer task.

Shutdown handlers execute sequentially. BLE Log init/deinit/enable/pause/flush
and controller lifecycle operations must remain serialized; concurrent lifecycle
calls are unsupported. `flush_in_progress` means flush has started, not that its
writers have drained, and must not be used to skip the pause wait.

The dynamic shutdown handler closes producer admission before flushing and
leaves it closed until reset. Queued logs can drain, while pending writes may be cancelled.
Normal operation, including example initialization, relies on periodic OPEN flushing;
startup statistics continue from INIT without an extra FLUSH snapshot or reset.

`ble_log_pause()` closes producer admission and waits for active
writers to exit, without draining transport output. Lifecycle owners must call
it from a caller-owned, yieldable task and serialize it with init, deinit, enable
and flush. ISR, critical sections, a suspended scheduler and shared system
callbacks (including ESP Timer) are unsupported. An
uninitialized module is a no-op. Pause closes
admission directly under the lifecycle lock, then wakes and waits for
writers using the existing drain loop. An already closed gate still requires
waiting for writers; it is not an early-return condition.
On all supported chips, once pause has run, controller disable leaves producer
admission closed until log deinit, even if the controller itself fails to disable.
The controller's error is still returned, but logging is not reopened. A subsequent
controller enable does not reopen it either: controller, host and HCI writes to
BLE Log remain disabled until a full log deinit/init cycle starts a new logging
session. Calling log init on an already initialized module is a no-op. Writes
rejected by the closed gate are intentionally disabled logging, not transport
losses; they do not consume sequence numbers or increment loss counters. This
policy keeps admission closed while deleted tasks may still be switching out.
Supporting continuous logging across controller disable/enable would require
a separate, synchronized reopening boundary. Buffered transport output can still drain. If
writers have not exited after 1 second, pause asserts
with admission closed instead of returning a timeout error. Builds with assertions
disabled keep waiting, so unfinished writers cannot be deleted. Buffer ownership
and waiter counts stay internal to BLE Log.

Writer admission does not take `ble_log_spin_lock`: controller logging may
already hold the controller lock, while timestamp sampling takes that lock
under the BLE Log lock. Lock-free admission avoids this lock-order deadlock.
A relaxed gate pre-check rejects calls that observe logging disabled without
touching the reference count; other calls increment the reference and recheck
the gate. These operations are not atomic together. A writer delayed after
the pre-check can increment after pause finishes draining; deleting its task
before it releases that reference can make the next drain assert (or keep
waiting with assertions disabled). This teardown window is temporarily
accepted to remove the writer-admission deadlock.

The drain uses the shared LBM lifetime reference count, which also covers
snapshots and console dumps. A successful claim remains an unfinished write
until commit; a lifecycle caller must commit its own claims before pausing.
Console dump is a diagnostic operation and must not overlap normal lifecycle
teardown. It holds the lifecycle lock while printing, so time spent waiting
for that lock is outside the 1-second writer-drain timeout.

A public or LL record that cannot fit completely in one pool transport is
rejected and counted as lost; BLE Log never emits a truncated record.

## Compression direct write

Compression encoders write directly into shared-pool storage:

```c
uint32_t handle;
uint8_t *payload = ble_log_claim(BLE_LOG_SRC_ENCODE, maximum,
                                 &handle, true);
if (payload) {
    size_t encoded = encode(payload, maximum);
    ble_log_commit(handle, encoded);
}
```

`ble_log_claim()` reserves the hidden frame header, ESP Timer timestamp, and
checksum. It waits for a shared transport in ordinary yieldable tasks when
`wait_for_transport` is true (writer backpressure); pass false to opt out.
The shared ESP Timer task and non-yieldable contexts fail fast either way.
A busy-pool rejection leaves a Global SN gap and increments the source's loss
counter, just like other pool acquisition failures.
Every successful claim must be committed exactly once before
`ble_log_deinit()`; `ble_log_commit(handle, 0)` cancels it. Handles include a
transport generation so a stale handle cannot commit a later claim in the same
lifecycle.

Mesh, ISO, Bluedroid, and NimBLE compression no longer allocate three static
payload buffers per channel. Every ENCODE record names its writer: the byte
after the source is a task id from a name-keyed registry. The registry is a
self-contained module (`ble_log_task_registry.c/h`, structured like the
UART redirection writer: a small append-only table shared by every ENCODE
writer; RAM cost 16 bytes per entry, sized by `CONFIG_BLE_LOG_TASK_ID_MAX`).

The registry broadcast is module-owned system output: every periodic snapshot
window, one INTERNAL frame (`BLE_LOG_INT_SRC_TASK_BINDING`) packs one
fixed-layout record per registered entry, binding each id to its task name.
It rides the registry's own dedicated transport with a sequence of its own
(a window skipped despite a non-empty registry leaves a gap in the binding
sequence, never in the Global SN or snapshot anchor count), is never counted in the
per-source written/lost stats, and never contends with the snapshot
transport or with user records for pool transports. A receiver that joined
late or lost a frame converges on the next window; a record of a new task
keeps its id and is bound by name at the next window. Announcements are
idempotent on the wire and best effort (a busy binding transport — the
previous broadcast still in DMA — skips a window).
Attribution is a property of the record, so concurrent writers to one source
need no serialization and never drop a record on contention. When the registry
is full, a new task degrades to the unknown id (`0xFF`) and its records are
still emitted.

## Configuration

| Option | Default | Meaning |
| --- | ---: | --- |
| `CONFIG_BLE_LOG_ENABLED` | n | Enable BLE Log |
| `CONFIG_BLE_LOG_POOL_TRANS_CNT` | 8 | Unified pool transport count, range 2..32 |
| `CONFIG_BLE_LOG_POOL_NON_YIELD_RESERVE_CNT` | 1 | ISR/critical reserve count |
| `CONFIG_BLE_LOG_POOL_TRANS_SIZE` | 640 | Bytes per shared transport; SPI builds require a multiple of four |
| `CONFIG_BLE_LOG_LL_ENABLED` | target dependent | Controller LL logging |
| `CONFIG_BLE_LOG_HCI_LOG_ENABLED` | y | HCI capture from Host or Controller, selected by transport |
| `CONFIG_BLE_LOG_TASK_ID_MAX` | 16 | Task-id registry size, range 2..32; 16 bytes of RAM per entry |
| `CONFIG_BLE_LOG_TS_SYNC_TOGGLE_IO_ENABLED` | n | Build the optional UART1 sync label output |
| `CONFIG_BLE_LOG_TS_ENABLED` | n | Deprecated compatibility entry selecting sync label output |
| `CONFIG_BLE_LOG_PRPH_USB` | n | Use the USB OTG device as transport (see below) |
| `CONFIG_BLE_LOG_PRPH_USB_SERIAL_JTAG` | n | Use USB Serial/JTAG as transport (see USB Serial/JTAG transport) |
| `CONFIG_TINYUSB_CDC_TX_BUFSIZE` | 2048 with BLE Log USB OTG | CDC TX FIFO size, at least one transport |
| `CONFIG_TINYUSB_CDC_EP_BUFSIZE` | 512 | CDC endpoint packet buffer. Keep 512 (the High-Speed bulk MPS) on High-Speed; on Full-Speed raise it to 1024, where the 64-byte MPS costs roughly half the achievable rate (see Buffer sizing) |
| `CONFIG_BLE_LOG_USJ_TX_BUFSIZE` | 2048 | USB Serial/JTAG driver TX ring; must be >= `CONFIG_BLE_LOG_POOL_TRANS_SIZE` |

Old multi-LBM sizing options remain hidden only so existing sdkconfig files can
be parsed; they no longer control allocation.

## USB transport

The USB transport copies each sealed transport into the TinyUSB CDC-ACM TX
FIFO and recycles it immediately; a FIFO that cannot hold a whole transport
drops it and prints a warning once per periodic window (transport and byte
counts, separate from pool loss). It works on any target with a USB OTG
peripheral, Full-Speed or High-Speed.

If the application does not already declare the USB device component, add it once from the project directory:

```bash
idf.py add-dependency "espressif/esp_tinyusb^2.0.0"
```

The command creates or updates `main/idf_component.yml`. The IDF Component
Manager fetches the dependency during project configuration.

Enable BLE Log and select USB OTG in the peripheral choice. This enables
TinyUSB CDC and defaults its TX FIFO to 2048 bytes. For custom buffer sizes,
set the TinyUSB options directly. TX must fit one BLE Log transport, EP
must be at least 64 bytes, and RX must be at least EP. The device
enumerates as VID 0x303A PID 0x10B1, product/interface string
`BLE-Log-Port (<target>)` (the base name is a literal prefix; the target
is the `IDF_TARGET` the image was built for), distinct from the TinyUSB/blbm
bridge `0x4001`.

### Buffer sizing

These three buffers are the transport path's whole absorption budget, and
they cost `TX_BUFSIZE + RX_BUFSIZE + 2 * EP_BUFSIZE` bytes of static RAM
(TinyUSB keeps one IN and one OUT endpoint buffer, both sized by
`EP_BUFSIZE`). The defaults - `TX 2048`, `RX 512`, `EP 512` - come to 3584
bytes. Measured with a producer that is faster than the link (perf
mode, 5 s steady-state windows, a High-Speed USB target on a later
ESP-IDF release):

| Setting | High-Speed | Full-Speed (ESP32-S3) |
| --- | --- | --- |
| `EP_BUFSIZE=64` | - | 0.58 MiB/s |
| `EP_BUFSIZE=256` | - | 0.88 MiB/s |
| `EP_BUFSIZE=512` | **7.5 MiB/s** | 0.97 MiB/s |
| `EP_BUFSIZE=1024` | 6.8 MiB/s | 1.03 MiB/s |
| `EP_BUFSIZE=2048` | 6.9 MiB/s | 1.05 MiB/s |
| `TX_BUFSIZE=1024`, `EP=512` | 7.1 MiB/s | - |
| `TX_BUFSIZE=4096`, `EP=512` | 7.5 MiB/s | - |

`EP_BUFSIZE` is the length of one bulk IN submission, while the packet size
in the device descriptor is fixed at 512 (High-Speed) or 64 (Full-Speed). On
High-Speed that makes 512 the sweet spot - one submission is exactly one
packet - and larger values lose about 9% for 1.5-4.5 KB more RAM. On
Full-Speed one 64-byte packet per submission is far too slow, so raise
`EP_BUFSIZE` to 1024; 2048 adds 2% for 3 KB. `RX_BUFSIZE` has no measured
effect on throughput; keep it at its `EP_BUFSIZE` minimum. `TX_BUFSIZE` buys
little below 2048 and nothing above it.

## USB Serial/JTAG transport

On a chip with only USB Serial/JTAG (C3, C6, H2), or when you want the USJ
jack instead of the USB OTG jack (S3), BLE Log can copy each
sealed transport into the USB-Serial-JTAG driver TX ring. The hardware FIFO
is 64 bytes and is not configurable. The device stays the ROM USB
Serial/JTAG identity (VID 0x303A PID 0x1001). The host opens that CDC-ACM
port. It does not match PID 0x10B1 or the product string `BLE-Log-Port`.

### First write waits for the host port open

The signal is the `SET_LINE_CODE` / `DTR_CHG` / `RTS_CHG` bits of
`USB_SERIAL_JTAG.int_raw`. The host sets them when it programs the port, and a
chip reset clears them. A transport produced before that first open
is dropped through the not-connected path, and counts as loss in the same
periodic window as a FIFO-full drop.

The latch proves the port was opened at least once since the chip reset,
not that it is open now. Re-enumeration without a chip reset (unplug and
replug, host reboot) leaves the latch set, so a commit can still land in the
new enumeration window. Not reproduced on hardware.

A second failure mode is independent of the gate.
`EP1_CONF.SERIAL_IN_EP_DATA_FREE` can read 0 from boot and never recover. The
driver ring then accepts transports that no interrupt drains, and the port
stays silent until the chip is reset. Observed in 1 of 8 boots.

ESP32-C3 and ESP32-S3 do not have those three interrupt bits. On those two
targets the transport writes as soon as the SOF-based
`usb_serial_jtag_is_connected()` reports connected, which is the behaviour
from before the gate.

On C6 the BLE Log peripheral default stays UART DMA (`SOC_UHCI_SUPPORTED`).
USJ is opt-in.

### Console and other FIFO owners

The default console sends output to both UART0 and USB Serial/JTAG.
With BLE Log enabled, configure two settings to use USJ for BLE Log and keep
application console output on UART0:

1. In `Component config → ESP System Settings → Channel for console secondary output`,
   choose `No secondary console` to release the USJ port.
2. In `Component config → Bluetooth → Common Options → BT Logs → BLE Log peripheral choice`,
   choose `Utilize USB Serial/JTAG as transport`.

If USJ is unavailable, a message above the transport selector shows the current owner or asks
you to enable the USB-Serial-JTAG module. Release the port or enable the module
as indicated, then select USJ.

If another caller installed the USJ driver at runtime, `ble_log_init`
returns false. The default TX ring is 2048 bytes and must hold at least one
`CONFIG_BLE_LOG_POOL_TRANS_SIZE` block.

### ROM dual-write on C3 and S3

`SECONDARY_NONE` is necessary but not sufficient on C3 and S3.

Those ROMs define `ESP_ROM_CONSOLE_OUTPUT_SECONDARY`: `uart_tx_one_char`
also writes each console byte to USJ. `cpu_start` then calls
`esp_rom_install_uart_printf()`, which forces ROM `g_usb_print` back to
true (the `ESP_ROM_HAS_ETS_PRINTF_BUG` workaround so IDF `esp_rom_printf`
still works after an eFuse/RTC ROM-log disable). Channel 2 of
`ets_printf` is the ROM secondary USB putc and stays installed when the
primary console is UART.

The result: UART console characters still appear on the same CDC-ACM node
as BLE Log, and they corrupt binary frames.

A successful `ble_log_prph_init` therefore:

- sets `g_usb_print = false` on `ESP_ROM_HAS_ETS_PRINTF_BUG` chips (C3, S3);
- calls `esp_rom_install_channel_putc(2, NULL)` on every USJ target.

`g_uart_print` is left true, so the UART console still prints. The mute is
not restored on deinit: restoring it would resume stuffing the FIFO after
the driver is gone. ROM paths that ignore `g_usb_print` (rare direct
`usb_serial_device_tx_one_char` calls) cannot be silenced from IDF.

C6, H2, and later USJ chips do not have that `g_usb_print` leak. Channel 2
is still uninstalled so `ets_printf` cannot use a leftover USB putc.

### Teardown

`ble_log_deinit` seals leftover transports and copies each one into the
USJ TX ring, or drops it if the ring cannot hold it. It then uninstalls
the driver. Bytes still in the ring are discarded. There is no
`usb_serial_jtag_wait_tx_done` call. An unbounded wait can hang when SOF
packets continue but the host is not reading the ACM port.

TinyUSB CDC uses the same COPY_FIFO contract. UART DMA waits for hardware
TX because that wait does not depend on a host reader.

### Light sleep

`CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION` depends on
`ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED`. BLE Log USJ keeps the console on
UART, so that option is hidden. BLE Log does not take an
`ESP_PM_NO_LIGHT_SLEEP` lock. If the application enables automatic light
sleep (`PM_ENABLE`), USJ output stops while the chip sleeps. Do not
combine BLE Log USJ with automatic light sleep. Take that lock in the
application if USJ must stay up during automatic light sleep.

### Which USB connector

The host identity is ROM USJ: `lsusb` shows `303a:1001` and Linux creates
`/dev/ttyACM*`. Open that ACM node. Do not open the JTAG interface.

`10c4:ea60` (CP210x) or `1a86:7523` (CH340) is a USB-UART bridge on UART0,
not USJ. BLE Log USJ cannot use that port. Official ESP32-C3-DevKitM-1 /
DevKitC-02 Type-C is USJ (GPIO18 D-, GPIO19 D+). UART0 is on the header
pins. Third-party C3 boards often wire the only USB connector to a UART
bridge and leave GPIO18/19 unconnected.

### Resource occupancy (USJ, measured on a later ESP-IDF release)

Measured on `ble_log_usj_test` with `idf.py size-files` / `--archives`
against `ble_log_usj_test.map`. Flash and static SRAM are link-map bytes.
Heap rows are the buffers this path allocates at `ble_log_init`, not
map `.bss`.

These figures come from a later ESP-IDF release, on a USB Serial/JTAG chip
that this release does not support. They are for reference only and are
unmeasured on this release's targets.

| Item | Flash | Static SRAM | Heap at init | Notes |
| --- | --- | --- | --- | --- |
| `ble_log_prph_usb_serial_jtag.c` | 614 B | 9 B | 0 | USJ peripheral only. |
| `libesp_driver_usb_serial_jtag.a` | 1949 B | 111 B | TX 2048 B + RX 128 B, plus the driver object, TX stash (64 B), mutex, idle semaphore, and USJ ISR | Pulled in because console is UART; BLE Log is the driver owner. |
| USJ-specific subtotal | 2563 B | 120 B | ~2.2 KB rings, plus driver object / synch / ISR | Incremental cost of choosing USJ vs a dummy peripheral that does not link the driver. |
| BLE Log COPY_FIFO (shared with TinyUSB CDC) | (in `ble_log_rt.c` / `ble_log_lbm_v2.c`) | | Dispatch task stack 1024 B (RISC-V; 2048 B on Xtensa); pool 8 x 640 B = 5120 B plus transport structs and the runtime queue | Same COPY_FIFO path as `CONFIG_BLE_LOG_PRPH_USB`. Not USJ-only. |

CPU: 6.3% of one core (FreeRTOS IDLE delta) while the USJ driver was
written at its drop-rate load. That figure was measured on a later ESP-IDF
release, on a USB Serial/JTAG chip running at 240 MHz that this release does
not support. It is for reference only, and it is unmeasured on this release's
targets. The measurement called `usb_serial_jtag_write_bytes` directly
(`timeout` 0, whole 640-byte frame or none, TX ring 2048). It is not
`ble_log_write_hex` occupancy. BLE Log uses the same write contract, so the
driver portion of CPU is that figure; pool encode and dispatch sit on top.
C6 is unmeasured. There is no DMA.

### Throughput

The TX ring is burst absorption. Overflow drops a whole sealed transport
and recycles the pool buffer. The dispatcher does not block, and a larger
ring does not increase the link rate.

| Fact | Value | Label |
| --- | --- | --- |
| Signaling | USB 2.0 Full Speed, 12 Mbit/s | Datasheet. Not a delivered-byte rate. |
| Hardware FIFO | 64 bytes TX and RX | `usb_serial_jtag.c` `USB_SER_JTAG_ENDP_SIZE`. |
| FS bulk ceiling | 19 x 64 B/ms = 1.216 MB/s | USB spec inference. |
| Driver drop rate | 750 KiB/s device, 726 KiB/s host | Measured on a later ESP-IDF release, on a USB Serial/JTAG chip at 240 MHz that this release does not support: reference only, unmeasured on this release's targets. n=5, 3 s, host-paced ACM reader. Same write contract as BLE Log (`write_bytes` timeout 0, whole 640-byte frame or none, TX ring 2048). The measurement called the driver directly, not `ble_log_write_hex`. CPU occupancy 6.3% (FreeRTOS IDLE delta). No DMA. C6 is unmeasured. |
| Software ring default | 2048 bytes | Same knee as the TinyUSB CDC TX FIFO, and the USJ ring floor recorded above. |

## Validation apps

```bash
. ./export.sh
cd components/bt/common/ble_log/test_apps/ble_log_test
idf.py build

cd ../ble_log_rt_test
idf.py build

cd ../ble_log_perf_test
idf.py build

cd ../ble_log_usb_test
idf.py build

cd ../ble_log_usj_test
idf.py build
```

`ble_log_test` validates golden v8 bytes, the consolidated Internal Snapshot,
source/HCI metadata and capture selection, pool exhaustion and reserve use,
snapshot busy loss, stale claims, and enable/disable/deinit races.
`ble_log_rt_test` covers batched dispatch, timer behavior, inflight statistics,
and repeated deinit races.
`ble_log_usb_test` is the USB OTG smoke / throughput / raw-pipe app (host-side
meters), and carries the dispatcher teardown interleaving check in
`CONFIG_BLE_LOG_USB_TEST_LIFECYCLE_MODE`.
`ble_log_usj_test` is the USB Serial/JTAG smoke / throughput app (ROM identity
0x303A:0x1001). Like the other four it is built manually: no BLE Log test
runner exists yet.
