| Supported Targets | ESP32-P4 | ESP32-S31 |
| ----------------- | -------- | --------- |

Stress tests for the dual-core L1 D-cache arbiter livelock workaround (`CONFIG_CACHE_ARBITER_LIVELOCK_FIX`).

Core 1 executes a tight 4-byte-aligned compressed load/branch spin loop while Core 0 repeatedly walks a 256 KiB buffer larger than L1 D-cache. With the ASSIST_DEBUG/BUS_MONITOR livelock workaround enabled, the test verifies that both cores complete without triggering a DBUS timeout panic and that all buffer updates remain intact.
