| Supported Targets | ESP32-H4 | ESP32-S31 |
| ----------------- | -------- | --------- |

# CAP Acceptor Example

(See the README.md file in the upper level `examples` directory for more information about examples.)

## Overview

This example implements the **Common Audio Profile (CAP) Acceptor** role on top of the selected BLE host stack (Bluedroid by default; NimBLE via the `sdkconfig.defaults.nimble` overlay) with ISO and LE Audio support. It can be built with one or both roles selected at build time: a **CAP Acceptor / BAP Unicast Server**, and / or a **CAP Acceptor / BAP Broadcast Sink** (with the BAP Scan Delegator role enabled). Dual-role builds are supported (BAP spec C.2). PACS is registered in all configurations with LC3 sink and source capabilities (any sampling frequency, 7.5 ms or 10 ms frame, up to 2 channels, 30..155 octets per frame, up to 2 frames per SDU). Sink and source PAC location are set to `FRONT_LEFT | FRONT_RIGHT` (note in `main.c`: with `MONO_AUDIO`, Samsung S24 declines unicast).

In **unicast** mode (`cap_acceptor_unicast.c`) the acceptor registers BAP unicast-server callbacks (config / reconfig / qos / enable / start / metadata / disable / stop / release) and CAP stream ops, and on enable of a sink ASE automatically issues `bap_stream_start` (Receiver Start Ready). When the source ASE starts, an internal TX scheduler begins sending dummy SDUs. In **broadcast** mode (`cap_acceptor_broadcast.c`) the acceptor registers BAP scan-delegator and broadcast-sink callbacks, drives PA sync (preferring PAST when the Assistant supports it) on request, receives BASE / BIGInfo / broadcast code, then calls `esp_ble_audio_bap_broadcast_sink_sync` on the BIS bitmap selected by the Assistant via BASS Modify Source — up to `CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT` BIS streams. The Broadcast Sink object is created on PA sync and deleted on PA loss; Assistant pause / resume keep the same sink. See **Broadcast Mode Internals** below for sequence, gate flags and sink lifecycle. Optional **self-scan** lets the acceptor scan for a broadcast source named `CAP Broadcast Source` and use a hardcoded broadcast code `1234` instead of waiting for a Broadcast Assistant.

The acceptor advertises connectable extended advertising on handle 0 with flags, the ASCS+CAS UUID list, CAS service data with targeted-announcement byte, ASCS targeted-announcement and contexts (unicast build), BASS service data (broadcast build), and the complete device name `cap_acceptor`. The GAP/GATT device name is set to `CAP Acceptor`.

## Requirements

* A board with BLE 5.2, ISO, and LE Audio support (e.g. ESP32-H4, ESP32-S31)
* Peer device running the paired example

## Configuration

Open menuconfig:

```bash
idf.py menuconfig
```

Under **Example: CAP Acceptor**:

* **Unicast** (`EXAMPLE_UNICAST`, default) — act as BAP Unicast Server; advertise CAS + ASCS for a CAP Initiator.
* **Broadcast** (`EXAMPLE_BROADCAST`) — act as BAP Broadcast Sink with Scan Delegator; advertise CAS + BASS.

The two options can be enabled together for a dual-role acceptor (BAP spec C.2). When **Broadcast** is selected and **Unicast** is disabled (dual-role + self-scan coexistence is not yet supported), an additional option appears:

* **Scan for Broadcast Sources without Broadcast Assistant** (`EXAMPLE_SCAN_SELF`) — start scanning at boot for a source advertising the name `CAP Broadcast Source`; on match, create the PA sync directly. If the BIG is encrypted, a Broadcast Code supplied by a Broadcast Assistant is used when present; otherwise the hardcoded fallback code `1234` is used. Without this option, a separate Broadcast Assistant must drive PA / BIS sync over BASS.

### Security & Pairing

Just-Works pairing (LE Secure Connections, no MITM, `BLE_SM_IO_CAP_NO_IO`) with bonding enabled, inherited from `../../common_components/example_init/ble_audio_example_init.c`. Change pairing or IO-cap there.

## Build & Flash

The base `sdkconfig.defaults` defaults to the **Bluedroid** host; idf.py automatically merges the per-target overlay (`sdkconfig.defaults.$IDF_TARGET`). To build with **NimBLE** host instead, layer `sdkconfig.defaults.nimble` on top via `-DSDKCONFIG_DEFAULTS` in a separate build directory with its own `sdkconfig`, because an existing `sdkconfig` takes precedence over the defaults.

### Bluedroid host (default)

```bash
idf.py --preview set-target esp32h4
idf.py -p PORT flash monitor
```

### NimBLE host

```bash
idf.py --preview -B build_nimble_esp32h4 -DSDKCONFIG=build_nimble_esp32h4/sdkconfig -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.nimble" set-target esp32h4
idf.py -B build_nimble_esp32h4 -DSDKCONFIG=build_nimble_esp32h4/sdkconfig -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.nimble" -p PORT flash monitor
```

For `esp32s31`, replace `esp32h4` with `esp32s31` in the commands above.

(Exit serial monitor with `Ctrl-]`.)

## Example Flow

1. `app_main` initializes NVS, the Bluetooth controller (`bluetooth_init`) and the LE Audio common layer (`esp_ble_audio_common_init`) with GAP and GATT callbacks.
2. `init_cap_acceptor` registers PACS, registers sink+source PAC capabilities, sets PAC location (`FRONT_LEFT | FRONT_RIGHT`) and supported/available contexts.
3. The selected sub-mode initializes itself: `cap_acceptor_unicast_init` registers BAP unicast-server callbacks, CAP stream ops on the sink and source streams, and a TX scheduler; or `cap_acceptor_broadcast_init` registers BAP scan-delegator and broadcast-sink callbacks plus broadcast stream ops.
4. `esp_ble_audio_common_start` starts the audio stack and the device name is set to `CAP Acceptor`.
5. If `EXAMPLE_SCAN_SELF` is set, `check_start_scan` starts extended scanning for the broadcast source.
6. `ext_adv_start` configures and starts connectable extended advertising on handle 0 with the CAS / ASCS / BASS service data appropriate to the build.
7. **Unicast**: on ACL connect the connection handle is stored. On MTU change the acceptor starts service discovery (acting as GATT client). The unicast server then handles config -> reconfig -> qos -> enable -> start (auto Receiver Start Ready for sink ASEs) -> metadata -> disable -> stop -> release per ASE; when the source ASE starts, the TX scheduler begins sending dummy SDUs.
8. **Broadcast**: on `pa_sync_req` the acceptor establishes PA sync — preferring HCI Periodic Advertising Sync Transfer (PAST) when the Assistant supports it, otherwise scanning for the source by address / SID. On PA sync the sink is created (inlined in `broadcast_pa_synced`) and lives until both PA and BIS are gone. BASE, BIGInfo and (if the BIG is encrypted) the broadcast code accumulate as gate flags. When the Assistant's BASS Modify Source pushes a non-zero `bis_sync` bitmap and all gates are open, `bap_broadcast_sink_sync` is called with a `streams[]` of size = popcount of the bitmap (≤ `CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT`). Assistant pause (`bis_sync = 0`) issues `_stop` but **does not delete** the sink; resume re-`_sync`s the same object so the cached BIGInfo / BASE / QoS stay valid. PA loss does **not** tear down the BIG — per BASS spec the two are independent. See **Broadcast Mode Internals** below for the full sequence and state machine.
9. On ACL disconnect the connection handle is reset and `ext_adv_start` re-arms advertising.

## Broadcast Mode Internals

The broadcast acceptor coordinates three roles — Scan Delegator (BASS server), Broadcast Sink (BAP), and PA / BIG sync at the LE controller — under a small flag state machine (with a single `atomic_int` for PAST wait/timeout synchronization). `check_sync_broadcast()` is the single fan-in that calls `bap_broadcast_sink_sync` once all gates are open; each callback that sets a gate invokes it.

### End-to-end sequence (Assistant-driven)

```
Source (SRC)        Assistant (ASS)            Acceptor (ACC)
   |                     |                          |
   |                     |---- ACL connect+pair --->|
   |                     |---- BASS Add Source ---->|  pa_sync_req_cb
   |                     |     (id, addr, sid)      |
   |                     |                          |
   |                                                |
   |    ----- PAST supported (peer + local) ----    |
   |                     |<--- PA state=INFO_REQ ---|  set after subscribe
   |                     |- HCI PA Sync Transfer -->|
   |                                                |
   |    ----------- else (no PAST) -------------    |
   |<------- periodic_adv_sync_create (scan) -------|
   |                                                |
   |============== PA sync established ============>|  broadcast_pa_synced
   |                                                |  -> create_broadcast_sink
   |============== PA report (BASE) ===============>|  base_recv_cb
   |                                                |  -> FLAG_BASE_RECEIVED
   |============== PA report (BIGInfo) ============>|  syncable_cb
   |                                                |  -> FLAG_BROADCAST_SYNCABLE
   |                                                |
   |    ------------ BIG encrypted -------------    |
   |                     |---- BASS Set BCode ----->|  broadcast_code_cb
   |                     |                          |  -> source_code_store(recv_state)
   |                                                |
   |                     |---- BASS Modify Source ->|  bis_sync_req_cb
   |                     |     (bis_sync bitmap)    |  -> FLAG_..._SYNC_REQUESTED
   |                                                |  check_sync_broadcast -> _sync
   |<========= HCI LE BIG Create Sync ==============|
   |                                                |
   |========== BIG Sync Established ===============>|  stream_started_cb
   |                                                |  -> FLAG_BROADCAST_SYNCED
   |============== ISO data (BIS) =================>|
```

### Sync-gate flags

`check_sync_broadcast()` short-circuits on the first unset gate and logs which one it waited on.

| Flag                              | Set by                                                              | Cleared by                                                                                        |
| --------------------------------- | ------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| `FLAG_PA_SYNCED`                  | `broadcast_pa_synced`                                               | `broadcast_pa_lost`                                                                               |
| `FLAG_BROADCAST_SYNCABLE`         | `syncable_cb` (BIGInfo)                                             | `broadcast_pa_lost` (BIS idle); `broadcast_sink_reset`                                            |
| `FLAG_BASE_RECEIVED`              | `base_recv_cb` (first BASE)                                         | `broadcast_pa_lost` (BIS idle); `broadcast_sink_reset`                                            |
| `FLAG_BROADCAST_CODE_REQUIRED`    | `syncable_cb` (`biginfo->encryption=1`)                             | `syncable_cb` (encryption=0); `broadcast_pa_lost` (BIS idle); `broadcast_sink_reset`              |
| `source_codes[]` (per `src_id`)   | `broadcast_code_cb` (BASS Set Broadcast Code, keyed by `recv_state` & `src_id`) | Overwritten when the same slot receives a new code; old `src_id` never matches a new source |
| `FLAG_BROADCAST_SYNC_REQUESTED`   | `bis_sync_req_cb` (bitmap ≠ 0); self-scan PA match                  | `bis_sync_req_cb` (bitmap = 0); `broadcast_sink_reset`                                            |
| `FLAG_BROADCAST_RESYNC_PENDING`   | `bis_sync_req_cb` before `_stop` (or while `STOP_PENDING`)          | `stopped_cb` after driving resync/rebuild; `_stop` failure; `broadcast_sink_reset`                |
| `FLAG_BROADCAST_STOP_PENDING`     | `broadcast_stream_stopped_cb` (last BIS stops)                      | `stopped_cb`; `broadcast_sink_reset`                                                              |
| `FLAG_BROADCAST_SINK_STALE`       | `broadcast_pa_lost` when sink is retained for an active/stopping BIG| `stopped_cb` (after stale sink rebuild); `broadcast_pa_lost` (BIS idle); `broadcast_sink_reset`   |
| `FLAG_PA_SYNCING` / `FLAG_PA_SYNC_CANCELLING` | `pa_sync_req_cb` (non-PAST) / `pa_sync_term_req_cb`       | PA sync/fail/lost events                                                                          |
| `FLAG_PA_PAST_CANCEL_NEEDED`      | `pa_sync_req_cb` after `pa_sync_with_past()` succeeds               | Any `PA_SYNC_PAST` event; `pa_sync_term_req_cb`; next `pa_sync_req_cb`; `INFO_REQ` rollback; ACL disconnect |
| `past_wait_src_id` (`atomic_int`) | `pa_sync_req_cb` before `INFO_REQ` (holds waiting `src_id`)         | Whichever comes first: `PA_SYNC_PAST` event, `pa_sync_term_req_cb`, ACL disconnect, or 10 s `past_timeout_cb` |
| `FLAG_BROADCAST_SYNCING`          | `check_sync_broadcast` after `_sync` returns OK                     | `stream_started_cb`; `stream_stopped_cb`                                                          |
| `FLAG_BROADCAST_SYNCED`           | `stream_started_cb`                                                 | `stream_stopped_cb`                                                                               |

`check_sync_broadcast()` runs `_sync` only when:

```
BASE_RECEIVED && BROADCAST_SYNCABLE
&& (!CODE_REQUIRED || source_code_find(recv_state) != NULL || SCAN_SELF fallback)
&& BROADCAST_SYNC_REQUESTED
&& PA_SYNCED && !BROADCAST_SINK_STALE && sink != NULL
&& !(SYNCED || SYNCING)
```

### Sink object lifecycle

```
              +---------+
   [start] -->| Created |
              +----+----+
                   |
                   | check_sync_broadcast -> _sync
                   v
              +---------+   Modify Source: new   +---------+
              | Syncing |<------------------------| Stopped |
              +----+----+         bis_sync       +----^----+
                   |                                  |
                   | stream_started_cb                | Assistant bis_sync = 0
                   v                                  | (source pause) OR
              +-----------+                           | bitmap change -> _stop
              | Streaming |---------------------------+
              +-----+-----+                           |
                    |                                 | BIG drops while PA gone
                    |                                 v
                    +--> stream_stopped_cb (set STOP_PENDING, !PA_SYNCED)
                                     |
                                     | stopped_cb: _delete + broadcast_sink_reset
                                     v
                                   [end]
```

Key invariants:

- **PA loss does NOT tear down a running BIS.** Per BASS § 3.2.1.6 / § 3.2.1.9, `PA_Sync_State` and `BIS_Sync_State` are independent. While BIS is streaming/syncing, `broadcast_pa_lost` only notifies the assistant (`PA_Sync_State = 0x00`) and clears PA-only local state (`sync_handle`, `FLAG_PA_SYNCED`); the BIG keeps running and audio continues to flow.
- **PA loss with BIS idle tears down the sink.** The sink is bound to the now-dead sync handle and its cached BASE / BIGInfo are stale. `broadcast_pa_lost` calls `_delete` (unless `FLAG_BROADCAST_STOP_PENDING` is set, in which case `stopped_cb` deletes after `bis_sync` clear) and clears `FLAG_BASE_RECEIVED` / `FLAG_BROADCAST_SYNCABLE` / `FLAG_BROADCAST_CODE_REQUIRED`. The assistant's subscription (`requested_bis_sync`, `FLAG_BROADCAST_SYNC_REQUESTED`, and the source's stored Broadcast Code in `source_codes[]`) is preserved so the next PA sync re-creates a fresh sink and resumes streaming.
- **Sink deletion and BIS resync both happen in `stopped_cb` (the `stopped` sink callback) once the BIG and BASS `bis_sync` are cleared.** `broadcast_stream_stopped_cb` of the last BIS only sets `FLAG_BROADCAST_STOP_PENDING` — it neither deletes nor re-`_sync`s, because `big_disconnect()` has not yet cleared `sink->big` / ISO channels. When PA is gone, `stopped_cb` deletes the sink and runs `broadcast_sink_reset()` (which does not disturb an in-progress PA sync request, cancellation, PAST wait, or active scan, and preserves a pending BIS resync selection if PA re-sync is in progress). When PA recovered while the old BIG was still active (`FLAG_BROADCAST_SINK_STALE`), `stopped_cb` deletes the stale sink and creates a fresh one bound to the new PA handle.
- `bis_sync_req_cb` going `X → 0` (Assistant pause) only issues `_stop`, never `_delete`. Going `X → Y` (BIS bitmap switch) likewise only `_stop`s and sets `FLAG_BROADCAST_RESYNC_PENDING`; `stopped_cb` then re-`_sync`s once the BIG is cleared. Re-writing the same non-zero bitmap after a spontaneous BIG drop (neither `SYNCING` nor `SYNCED`) re-triggers `check_sync_broadcast()`.
- **Non-PAST scanning and 10 s PAST `esp_timer` timeout.** Non-PAST `pa_sync_req_cb` enables extended scanning if not already scanning (required by Core §7.8.67) and stops it once PA sync finishes/fails/cancels (unless `CONFIG_EXAMPLE_SCAN_SELF=y`); non-PAST sync has no local timer and continues until the sync completes, fails, or the Assistant writes `PA_Sync = 0`. PAST requests arm a 10 s `esp_timer`: if SyncInfo does not arrive in time, `past_timeout_cb` writes `PA_Sync_State = NO_PAST (0x04)` (BASS §3.1.1.4/§3.1.1.5) and `pa_past_cancel()` is deferred to the next `pa_sync_req_cb` or `pa_sync_term_req_cb`.
- `pa_sync_term_req_cb` handles three cases: (1) if PA sync is established, it issues HCI Periodic Advertising Terminate Sync without clearing `broadcast_sink.sync_handle` (cleanup runs from `BLE_GAP_EVENT_PERIODIC_SYNC_LOST` → `broadcast_pa_lost`; resetting early would make that gate miss); (2) if a non-PAST `pa_sync_create()` is pending, it issues `pa_sync_cancel()` and sets `FLAG_PA_SYNC_CANCELLING` so new sync requests return `-EBUSY` until the cancel completes (raced sync establishments are immediately terminated without creating a sink); (3) if waiting for PAST (`past_wait_stop()` returns true), it disarms PAST receive via `pa_past_cancel()`, clears local waiting state, and sets `PA_Sync_State = NOT_SYNCED` (late-arriving PAST events are terminated/ignored without affecting subsequent syncs).

### Event handling

| Event                                                        | Action                                                                                                       |
| ------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------ |
| **PA lost while BIS active** (broadcaster moved mid-stream)  | Set `PA_Sync_State = 0x00`; clear PA-only state (`sync_handle`, `FLAG_PA_SYNCED`). Sink + BIS untouched; BIG keeps running. |
| **PA lost while BIS idle** (Assistant `PA_Sync = 0`, or PA dropped after Assistant paused BIS) | Set `PA_Sync_State = 0x00` (skipped if BASS already updated it in-place); clear PA-only state; unless `FLAG_BROADCAST_STOP_PENDING` is set (BIG teardown in flight — `stopped_cb` deletes after `bis_sync` clear), `_delete` the sink and clear `FLAG_BASE_RECEIVED` / `FLAG_BROADCAST_SYNCABLE` / `FLAG_BROADCAST_CODE_REQUIRED`. The next PA sync starts from a clean sink and lets the lib redeliver BASE / BIGInfo. |
| **Modify Source `bis_sync = 0`** (PA still synced)           | `bis_sync_req_cb` clears `FLAG_BROADCAST_SYNC_REQUESTED` then `_stop`s the BIG. Sink retained.               |
| **Modify Source bitmap change** (PA still synced, streaming) | Update `requested_bis_sync` + `FLAG_BROADCAST_SYNC_REQUESTED` + set `FLAG_BROADCAST_RESYNC_PENDING`, then `_stop`. `stopped_cb` clears the flag and re-`_sync`s with the new bitmap once the BIG is cleared. |
| **BIG drops while PA still synced** (e.g. broadcaster pause) | `stream_stopped_cb` clears SYNCED/SYNCING and exposes the loss via `BIS_Sync_State`. `FLAG_BROADCAST_RESYNC_PENDING` is not set, so no auto-retry — per BASS § 3.2.1.9 the assistant drives recovery via Modify Source (even with the same non-zero BIS bitmap). |
| **PA recovers while old BIG still running** (`FLAG_BROADCAST_SINK_STALE`) | `broadcast_pa_synced` publishes `PA_Sync_State = SYNCED` without calling `_sync`; once the old BIG stops, `stopped_cb` deletes the stale sink and creates a fresh sink bound to the new PA handle (preserving BIS selection if `RESYNC_PENDING`). |
| **BIG drops after PA lost** (broadcaster turned off)         | `broadcast_stream_stopped_cb` of the last active stream sees `!PA_SYNCED` and sets `FLAG_BROADCAST_STOP_PENDING`; `stopped_cb` then runs `_delete` + `broadcast_sink_reset` once BASS has cleared `bis_sync`. Multi-BIS: earlier callbacks just decrement `active_streams` so the flag is not set while the sink is still in use. |
| **Assistant Remove Source**                                  | Spec allows only when BIS not synced; lib handles, app sees no special event.                                |

Two recurring patterns that drive the above behavior:

- **Update local state before calling `_stop`/`_delete`.** The lib may fire `stream_stopped_cb` synchronously from within `_stop`, so the callback must see the post-stop state. Applies in `bis_sync_req_cb` (updates `requested_bis_sync` + flag before `_stop`) and `broadcast_pa_lost` (no longer calls `_stop`).
- **Sink lifetime is BIS-driven, not PA-driven.** Sink is created on first PA sync and deleted (from `stopped_cb`, after BASS clears `bis_sync`) only when the BIG itself stops and PA is also gone. This matches BASS spec's independent PA/BIS state model.

### Multi-BIS (stereo) configuration

`CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT` selects how many BIS streams the acceptor can sync to simultaneously. The `broadcast_sink.cap_streams[N]` array is sized to this value; `bis_sync_req_cb` rejects bitmaps whose popcount exceeds it (`-ENOMEM` back to BASS), and `check_sync_broadcast` builds the `streams[]` argument from the requested bitmap. `broadcast_sink.active_streams` tracks how many of those BIS are currently streaming so that `_delete` / re-sync only run after the *last* stream's `stopped_cb` — calling them while another BIS is still active hits the lib's `BapBsnkNotIdle` path.

For Auracast stereo against a Samsung Galaxy (typical bitmap `0x3` = BIS 1 + BIS 2), set this to `2` in the sdkconfig.

## Expected Log

TAG: `CAP_ACC`.

### Unicast mode

```
I (xxx) CAP_ACC: Advertising started (handle 0)
I (xxx) CAP_ACC: Connected: handle ... role ... peer ...
I (xxx) CAP_ACC: Security: handle ... level ... bonded ...
I (xxx) CAP_ACC: MTU updated: handle ... mtu ...
I (xxx) CAP_ACC: Service discovery started: handle ...
I (xxx) CAP_ACC: Service discovery complete: handle ...
I (xxx) CAP_ACC: [SNK] Config request, codec cfg:
I (xxx) CAP_ACC: [SNK #0] Stream configured, QoS preference:
I (xxx) CAP_ACC: [SRC] Config request, codec cfg:
I (xxx) CAP_ACC: [SRC #0] Stream configured, QoS preference:
I (xxx) CAP_ACC: [SNK #0] QoS request:
I (xxx) CAP_ACC: [SNK #0] QoS set
I (xxx) CAP_ACC: [SRC #0] QoS request:
I (xxx) CAP_ACC: [SRC #0] QoS set
I (xxx) CAP_ACC: [SNK #0] Enable request (meta_len ...)
I (xxx) CAP_ACC: [SNK #0] Stream enabled
I (xxx) CAP_ACC: [SRC #0] Enable request (meta_len ...)
I (xxx) CAP_ACC: [SRC #0] Stream enabled
I (xxx) CAP_ACC: [SNK #0] Stream started
I (xxx) CAP_ACC: [SRC #0] Start request
I (xxx) CAP_ACC: [SRC #0] Stream started
```

On teardown / disconnect:

```
I (xxx) CAP_ACC: [SNK #0] Stop request
I (xxx) CAP_ACC: [SNK #0] Stream stopped, reason 0x...
I (xxx) CAP_ACC: [SNK #0] Release request
I (xxx) CAP_ACC: [SNK #0] Stream released
I (xxx) CAP_ACC: Sink stream released
I (xxx) CAP_ACC: Disconnected: handle ... reason 0x...
I (xxx) CAP_ACC: Advertising started (handle 0)
```

**Note — disconnect race.** On peer-initiated disconnect (e.g. supervision timeout, peer drops the link) with active streams, an additional Bluedroid error may interleave:

```
W (xxx) BT_APPL: gattc_conn_cb: if=4 st=0 id=4 rsn=0x8
W (xxx) BT_HCI: hcif disc complete: hdl 0x0, rsn 0x8 dev_find 1
I (xxx) CAP_ACC: [SNK #0] ISO disconnected, reason 0x08
I (xxx) CAP_ACC: [SNK #0] Stream disabled
E (xxx) BT_APPL: Unknown connection ID: 3 fail sending notification
I (xxx) CAP_ACC: [SNK #0] Stream stopped, reason 0x08
```

`Unknown connection ID` is harmless. GATT notifications for the ASE state changes are queued for Bluedroid to send. If Bluedroid clears the BTA connection on the ACL disconnect before those queued sends drain, they fail with this error. The peer has already disconnected, so the missed notifications have no effect on either side.

### Broadcast mode (Broadcast Assistant)

```
I (xxx) CAP_ACC: Advertising started (handle 0)
I (xxx) CAP_ACC: Connected: handle ... role ... peer ...
I (xxx) CAP_ACC: Security: handle ... level ... bonded ...
I (xxx) CAP_ACC: Receive state updated, pa_sync 0x... encrypt 0x...
I (xxx) CAP_ACC: Received request to sync to PA (PAST not available): ...
I (xxx) CAP_ACC: Syncing without PAST
I (xxx) CAP_ACC: PA sync ... synced for broadcast sink
I (xxx) CAP_ACC: Creating broadcast sink for broadcast ID 0x......
I (xxx) CAP_ACC: BASE received
I (xxx) CAP_ACC: BIGInfo received
I (xxx) CAP_ACC: BIS sync request received (src_id ...): 0x........
I (xxx) CAP_ACC: Syncing to broadcast with bitfield 0x........
I (xxx) CAP_ACC: [SNK #0] Stream started
```

### Broadcast mode (self-scan)

```
I (xxx) CAP_ACC: Advertising started (handle 0)
I (xxx) CAP_ACC: Scanning for broadcast source...
I (xxx) CAP_ACC: Syncing without PAST from scan
I (xxx) CAP_ACC: PA sync ... synced for broadcast sink
I (xxx) CAP_ACC: Creating broadcast sink for broadcast ID 0x......
I (xxx) CAP_ACC: BASE received
I (xxx) CAP_ACC: BIGInfo received
I (xxx) CAP_ACC: Syncing to broadcast with bitfield 0x........
I (xxx) CAP_ACC: [SNK #0] Stream started
```

On PA sync loss:

```
I (xxx) CAP_ACC: [SNK #0] Stream stopped, reason 0x...
I (xxx) CAP_ACC: Broadcast sink stopped, reason 0x...
I (xxx) CAP_ACC: PA sync lost: sync_handle ... reason 0x...
I (xxx) CAP_ACC: Scanning for broadcast source...
```

## Peer Pairing

Run the [initiator](../initiator/) on a second board with the matching role — both `EXAMPLE_UNICAST`, or both `EXAMPLE_BROADCAST`. For a CAP handover, run the [handover](../handover/) example instead, which needs both roles on this acceptor.

### Unicast

1. Flash this acceptor with `EXAMPLE_UNICAST`; it advertises connectable with CAS + ASCS service data and PACS contexts.
2. Flash the initiator with `EXAMPLE_UNICAST`; it scans, finds CAS, connects and pairs.
3. The acceptor exchanges MTU, runs service discovery, then handles ASCS config / qos / enable for both sink and source ASEs.
4. The sink ASE auto-starts on enable (Receiver Start Ready); the source ASE starts on the initiator's `start` and the acceptor's TX scheduler begins.
5. Bidirectional audio runs until either side disconnects.

### Broadcast

1. Flash the initiator with `EXAMPLE_BROADCAST`; it advertises as `CAP Broadcast Source` (broadcast ID `0x123456`) and starts the BIG.
2. Flash this acceptor with `EXAMPLE_BROADCAST`. Either enable `EXAMPLE_SCAN_SELF` to self-scan for the source by name (broadcast code `1234`), or leave it disabled and use a separate Broadcast Assistant that connects via BASS to drive PA / BIS sync.
3. The acceptor PA-syncs, receives BASE and BIGInfo, and syncs one BIS per sink stream it has (`CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT`), up to what the first subgroup of the BASE offers: `[SNK #0] Stream started`, `[SNK #1] Stream started`.
4. On PA sync loss the acceptor cleans up; in self-scan mode it restarts scanning.

### Handover

1. Build this acceptor with both `EXAMPLE_UNICAST` and `EXAMPLE_BROADCAST` (the defaults),
   so it exposes ASCS and BASS at the same time. No code change is needed.
2. Flash the [handover](../handover/) example on the other board. It connects, discovers
   CAS, the ASEs and BASS, starts unicast audio, then alternates between unicast and broadcast.
3. On a unicast-to-broadcast handover the acceptor sees its sink ASEs released, then a
   BASS Add Source from the collocated Commander, and PA/BIS-syncs to the new source.
4. On the way back the receive state is cleared and the sink ASEs are configured again.

Only the sink direction moves; a broadcast Audio Stream has no return path, so the source
ASE is not part of the procedure.

#### The sink stream pool is shared

Unicast and broadcast draw sink streams from the **same** pool: `stream_alloc(SINK)` hands out
`peer.sink_streams[]` entries whose endpoint is unbound. That is what lets a handover reuse the
objects, and it also means that while every sink stream carries a BIS there is none left to accept
a unicast Config.

The acceptor says so rather than letting the Initiator discover the shortage through a `NO_MEM`:
`sink_availability_update()` sets the **PACS Available Audio Contexts** for the sink direction to
`NONE` while receiving, and restores them when reception stops. CAP §7.3.1.8 / §7.3.1.9 describe
exactly this ("Start of reception **can** affect an Acceptor's availability for unicast Audio
Streams. In this case, the Acceptor **will** update its Available Audio Contexts characteristic").

It is driven off **BIS_Sync** in the Broadcast Receive State rather than off a local
"broadcasting" flag, because BIS_Sync is the field an Assistant clears *first* when it stops our
reception — which puts the restore comfortably ahead of the unicast Config that follows in a
broadcast-to-unicast handover.

#### PAST is expected, self-scan is not

The handover example is a collocated broadcaster and hands its periodic advertising train over
with **Set Info Transfer**. This acceptor must therefore be built **without** `EXAMPLE_SCAN_SELF`
(its Kconfig already makes that mutually exclusive with `EXAMPLE_UNICAST`). It reports
`PA_Sync_State = 1` (*SyncInfo Request*) and waits for the transfer; the Source ID arrives in the
**high octet** of the transfer's service data.

#### Source IDs are ours to assign, and they are reused

BASS Table 3.9: the Source_ID is *assigned by the server* and only has to be unique among the
receive states **currently exposed**. `next_src_id()` is a byte counter that skips values held by
active receive states, so a number becomes available again as soon as its receive state is
removed, and wraps after 256 allocations.

Two consequences worth knowing when reading logs:

* A receive state **outlives the Initiator's reboot** — it lives here. That is why the handover
  example sweeps and clears leftovers when it connects; without that, its first Add Source after a
  reflash is rejected with `0xFC` for duplicating the {address, SID, Broadcast ID} triple
  (BAP §6.5.4).
* Source IDs keep climbing across the peer's restarts and only restart from 0 when **this** board
  reboots. A jump back to 0 in the log means the acceptor restarted, not that a counter wrapped.
