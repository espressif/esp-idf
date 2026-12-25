| Supported Targets | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-S31 |
| ----------------- | -------- | -------- | --------- | --------- |

# WiFi power save (PS) light-sleep PD

Two-DUT test. One board is the SoftAP, the other is the STA. After a light sleep, the test checks `PMU_SLEEP_PD_TOP` and `PMU_SLEEP_PD_MODEM` for these scenarios:

- WiFi initialized, not started
- STA connected with `WIFI_PS_MIN_MODEM` or `WIFI_PS_MAX_MODEM` (modem domain powers down only when MAC/BB retention is enabled; peripheral power-down selects that retention)
- STA connected with `WIFI_PS_NONE` (light sleep does not run)
- STA after `esp_wifi_stop()`, light sleep, and restart/reconnect

Build configs: `default`, `macbb`, `macbb_enhanced`, `pd_top`, `pd_top_enhanced`.
