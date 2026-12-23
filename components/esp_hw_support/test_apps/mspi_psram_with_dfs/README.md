| Supported Targets | ESP32-P4 | ESP32-S3 |
| ----------------- | -------- | -------- |

This project tests if PSRAM can work under different CPU clock configurations.
To add new configuration, create one more sdkconfig.ci.NAME file in this directory.

The `cache_sync_*` configurations test a cache sync in an ISR on one core during a
frequency switch on the other core (ESP32-P4 only).
