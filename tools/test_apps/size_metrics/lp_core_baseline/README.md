| Supported Targets | ESP32-C5 | ESP32-C6 | ESP32-P4 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | --------- |

# LP Core Baseline Size Metrics App

This is an integration app for size metrics tracking. It loads a minimal LP core program that only increments a counter, woken up periodically by the LP timer. The pytest case only checks that the app boots; it also makes CI keep the build directory, which the size metrics collection needs.

## Purpose

Establish a floor measurement for the LP core runtime and detect regressions in:
- LP core startup code and runtime libraries
- LP core linker scripts
- LP core toolchain changes

## Source Frozen

This app is **source-frozen**. The application code and the LP core program should never change unless forced by SDK API changes. Any size change detected in CI is attributable to SDK changes, not application code evolution.

## Configuration

- Built with `-Os` (size optimization), trimmed to the `main` component and its dependencies
- Single `default` build config, built for every target with an LP core

## Metrics Tracked

- `lp_core_size`: text/rodata/data/bss/total of the LP core binary, read with esp-idf-size from its map file, plus the size of its memory region (`CONFIG_ULP_COPROC_RESERVE_MEM`)
- `app_size`: total flash/DRAM/IRAM usage of the main app, which includes the LP core loader code

See `tools/ci/metrics/size_metrics/README.md`.
