# Threat model

## What this project does and where untrusted input enters

ESP-IDF is the SDK and runtime (FreeRTOS, drivers, network and Bluetooth
stacks, crypto, bootloader) for Espressif SoCs. It is compiled into the
firmware of deployed devices, so a bug here ships in every product built on
it. Assume the device sits on a network or within radio range of an attacker.

Untrusted input, with the attacker position that controls it:

- **Wi-Fi (attacker in radio range, or a rogue/compromised AP):** 802.11
  management frames, EAPOL-Key (4-way and group handshake), SAE commit and
  confirm, WPS, DPP, and EAP from an enterprise network (EAP-TLS, PEAP, TTLS
  and their inner methods).
- **IP network (any peer that can reach the device):** IPv4/IPv6, TCP, UDP,
  ICMP, DHCP and DNS responses, in lwIP and its ESP-IDF port.
- **Application protocols implemented in ESP-IDF:** requests to
  `esp_http_server` (including WebSocket frames), responses to
  `esp_http_client`, TLS handshakes and certificates in either direction
  (mbedTLS and `esp-tls`), and `tcp_transport`.
- **Firmware update:** everything an update server returns to
  `esp_https_ota` / `app_update`, including the image itself before its
  signature is verified.
- **Bluetooth (attacker in radio range):** HCI events reaching the NimBLE or
  Bluedroid host, L2CAP, ATT/GATT, SMP pairing, and Bluedroid's Classic
  profiles.
- **IEEE 802.15.4 / Thread (attacker in radio range):** frames reaching the
  `ieee802154` driver and the OpenThread stack (MAC, MLE, CoAP, commissioning).
- **Provisioning and local control:** `protocomm` session establishment and
  payloads over SoftAP, BLE or the UART console (`protocomm_console`, for an
  attacker with serial access), and `esp_local_ctrl` requests.
- **TEE (`esp_tee`):** the REE application is the attacker. Secure service
  calls and the arguments and buffers it passes to the TEE are untrusted.
- **Physical attacker reading or writing flash:** the code that enforces
  Secure Boot and Flash Encryption (`bootloader_support`, `esp_image_verify`),
  and code that parses what it reads back from flash: the partition table,
  otadata, NVS, FAT and SPIFFS partitions and other stored data. Crafted
  contents that corrupt memory are in scope; see the severity section for
  their rating.

Trusted: application code that calls ESP-IDF APIs (not trusted by `esp_tee`;
see above), Kconfig/sdkconfig choices, eFuse values, the build host, and keys
and certificates the application supplies.

## Components that matter most / least

This list sets priorities, not scope: code that handles the untrusted input
above is in scope in whatever component it is, including components split or
renamed after this list was written.

Most important:

- `components/wpa_supplicant` (both `esp_supplicant/` and the upstream-derived
  `src/`), and `components/esp_wifi` source outside `lib/`.
- `components/lwip` (port and stack) and `components/esp_netif`.
- `components/esp_http_server`, `components/esp_http_client`,
  `components/tcp_transport`, `components/esp-tls`.
- `components/esp_https_ota`, `components/app_update`,
  `components/bootloader_support`, `components/esp_image_verify`.
- `components/mbedtls` (the `port/` directory and the hardware-accelerated
  AES, SHA, RSA/MPI, ECC and ECDSA drivers it calls).
- `components/bt/host/nimble`, `components/bt/host/bluedroid`,
  `components/protocomm`, `components/esp_local_ctrl`.
- `components/openthread` (port and the `openthread` submodule) and
  `components/ieee802154`.
- `components/esp_tee` (secure services and the REE/TEE boundary).

Lower priority but in scope: storage (`nvs_flash`, `fatfs`, `spiffs`),
`esp_event`, and other drivers.

Third-party code is in scope as shipped in ESP-IDF: the mbedTLS, lwIP,
NimBLE and OpenThread submodules, and the in-tree sources derived from
upstream wpa_supplicant (`components/wpa_supplicant/src`). In each report, say
whether the bug is in Espressif changes or also present upstream.

Out of scope:

- Prebuilt binary libraries (for example `components/esp_wifi/lib`,
  `components/esp_phy/lib`, `components/openthread/lib`, Bluetooth
  controller libraries). Their source is not here; do not guess at their
  internals.
- `tools/` (host-side Python and scripts), `docs/`, and test-only code.
- The logic of example applications themselves. Examples are the drivers
  that exercise ESP-IDF; a bug only in example code is not an ESP-IDF bug.

## How to exercise it

The image builds the apps in `/src/.oss-scanner/apps.txt` for each chip in
`$OSS_TARGETS` (set in the image's environment), and runs them in **esp-emu**,
Espressif's SoC emulator. Builds are in `/opt/oss-scanner/builds/<id>-<chip>/`
(`merged_flash.bin`, `build/*.elf`, `sdkconfig`); `BUILD_STATUS` there lists
which builds succeeded, with a `WARN` line for each harness check (hostapd,
the `wifi_sta` smoke run) that failed while the image was built.

Run an app: `/src/.oss-scanner/run_emu.sh <id> <chip> [esp-emu flags]`.
`esp-emu --help` lists all flags; `--exit-on`, `--timeout`, `--inject` and
`--inject-on` are useful for scripted runs.

| id | Attack surface | Attacker position |
|---|---|---|
| `wifi_sta` | supplicant: WPA3-SAE association (WPA2-PSK: add `--wifi-auth wpa2-psk`) | esp-emu's built-in AP |
| `wifi_eap` | supplicant: WPA3-Enterprise, EAP-TLS (PEAP/TTLS: rebuild with the example's Kconfig) | rogue RADIUS server: start `hostapd /src/.oss-scanner/rogue_radius/hostapd.conf`, or your own server on 127.0.0.1:1812 (secret `testing123`) |
| `http_server` | `esp_http_server` | host `127.0.0.1:18080` -> device port 80 |
| `ws_server` | `esp_http_server` WebSocket | host `127.0.0.1:18081` -> device port 80 |
| `https_server` | TLS server (mutual TLS), `esp_http_server` | host `127.0.0.1:18443` -> device port 443. Without a client certificate you reach the handshake only; as an authenticated client use `examples/protocols/https_server/simple/main/certs/client_cert.pem` and `client_key.pem` |
| `ota_client` | `esp_https_ota`, image handling, TLS client (`esp-tls`, mbedTLS) | malicious HTTPS update server on host `127.0.0.1:8070`: `python3 /src/.oss-scanner/ota_server.py <dir>` serves `<dir>/hello_world.bin` with a certificate from the harness CA in `/opt/oss-scanner/ota_tls/` (`ca.key` there signs others, and `--cert`/`--key` serve them). The device trusts that CA and ESP-IDF's common CA bundle (the example's certificate-bundle defaults). The device fetches `https://10.0.2.1:8070/hello_world.bin` once at boot (version check off, so any image goes through download and verification). Updates must be signed with the harness key `/opt/oss-scanner/app_signing.pem` (RSA-3072, Secure Boot V2 signature format; hardware Secure Boot is off). The build leaves a signed `build/advanced_https_ota.bin` and the same image unsigned, `build/advanced_https_ota-unsigned.bin`, both with secure padding; the offline rebuild below signs a changed `ota_client` the same way. To sign another image, build it with `esptool --chip <chip> elf2image --secure-pad-v2`, then `python -m espsecure sign-data --version 2 --keyfile /opt/oss-scanner/app_signing.pem -o signed.bin image.bin` |
| `ble_periph` | NimBLE host, GATT, SMP | Bumble as controller and remote central (below) |
| `flash_enc` | flash encryption in release mode (key made and flash encrypted on the first boot), NVS encryption with its keys in an encrypted `nvs_keys` partition, FAT on encrypted and plain partitions | physical access to flash. Each run starts from plaintext flash and blank eFuses. To keep the encrypted flash and the burned eFuses between runs, run `esp-emu` on a copy of the build's `merged_flash.bin` with `--save-state` and `--efuse <file>`; `--control-tcp` takes `write-region` and `read-region` to change raw flash while the device runs |
| `supplicant_ut` | supplicant unit tests (SAE, crypto) | Unity menu over UART (stdin, or `--inject`) |

`/src/.oss-scanner/selftest.sh` runs every app above against its peer and
checks the response; read it for working examples of each attacker setup.

In esp-emu, the device's gateway `10.0.2.1` reaches the host's
`127.0.0.1`, so a client app can be pointed at a server you run on the host.

BLE: start a virtual controller pair, then the device, then your central:
`/opt/bumble/bin/python -m bumble.apps.controllers tcp-server:127.0.0.1:9544 tcp-server:127.0.0.1:9545`;
`run_emu.sh ble_periph <chip>` attaches the device to port 9544, and a Bumble
script on `tcp-client:127.0.0.1:9545` acts as the remote central.

There is one ESP-IDF tree: `/opt/esp/idf` (the image's `IDF_PATH`) is a
symbolic link to `/src`. Report paths relative to `/src`.

To test a patch or a changed configuration, rebuild offline. With
`D=/opt/oss-scanner/builds/<id>-<chip>`:
`. "$IDF_PATH/export.sh" && idf.py -C $D/app -B $D/build -D SDKCONFIG=$D/sdkconfig build merge-bin -o $D/merged_flash.bin`.
Patches to ESP-IDF go in `/src`. Each build has a private copy of its app in
`$D/app` with its managed components already downloaded, so a change to the
example's own code goes there. Build logs are in `/opt/oss-scanner/builds/*.log`.

The images are not built with KASAN (`CONFIG_COMPILER_KASAN`, experimental).
Builds use comprehensive heap poisoning, stack protector, stack-end
watchpoints and halt-on-panic, so
corruption shows as `CORRUPT HEAP`, `Stack smashing protect failure`, or a
`Guru Meditation Error` with a backtrace (decode it with the ELF).

To debug, start esp-emu with `--gdb 1234 --gdb-halt` and attach the chip's
GDB (`xtensa-<chip>-elf-gdb` for an Xtensa chip, `riscv32-esp-elf-gdb` for a
RISC-V one) with the build's ELF. Use
`hbreak` for breakpoints; the stub shows core 0 only.

Limits of the emulator. Code behind these is still in scope for review;
these limits only affect whether you can reproduce at runtime:

- The AP is internal to esp-emu; you cannot yet inject arbitrary 802.11
  management, SAE or EAPOL frames. Supplicant handling of hostile AP frames is
  for source review (reproduce through `supplicant_ut` where possible).
- Bluedroid does not run in esp-emu; only NimBLE does.
- esp-emu can forward 802.15.4 frames over UDP (`--thread-sim`, to another
  emulator or an OpenThread POSIX simulation), but no Thread app is built
  here, so OpenThread and `ieee802154` are for source review or an app you
  build.
- No app in this image uses `esp_local_ctrl` or `esp_tee`; review them as
  source.
- esp-emu enforces RISC-V PMP and PMA, the APM and TEE permission
  controllers, and the PMS monitors, as its feature list documents. An
  isolation bypass that reproduces only in esp-emu may be an emulator gap: say
  so in the report.
- The emulator is not cycle-accurate. Timing results from it are meaningless.
- A hang, an unmodelled-register message, or a fault that only happens in
  esp-emu is an emulator limit, not a vulnerability. Say in the report if a
  finding was only reproduced in emulation.

## How you rate severity

Name every non-default Kconfig option a finding needs.

Rate a finding as if the feature it is in were enabled as a product would
ship it. Enabling a component (Bluetooth, the HTTPS server, Thread, the TEE)
or a security feature (Secure Boot, Flash Encryption, signed apps) does not
lower the rating. An option that weakens security or is meant for debugging
(for example `CONFIG_ESP_TLS_INSECURE`,
`CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY`, `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`)
does: the weakening the option itself documents is left alone (see below),
and any other bug reachable only with it is rated one level lower. The
harness overlays in `.oss-scanner/` do not count as such options.

A bug reachable only by an attacker with physical access who writes flash
(crafted stored data, as above) is rated one level lower than the same bug
reachable remotely, and the report says that it needs physical access. Rate
it as if Secure Boot were enabled, since without it that attacker could
replace the firmware instead. A bypass of Secure Boot or Flash Encryption is
not lowered: those features exist to stop this attacker.

- **Critical:** memory corruption reachable remotely before authentication
  (radio range or network) with a plausible path to code execution; bypass of
  Secure Boot, Flash Encryption, or OTA/app image signature verification;
  memory corruption in the TEE, or a break of TEE isolation, triggered from
  the REE.
- **High:** remote pre-authentication out-of-bounds write without
  demonstrated control; controllable memory corruption reachable by an
  authenticated peer; authentication bypass in SAE, EAP, the 4-way handshake,
  BLE pairing or provisioning; disclosure of keys or credentials (PMK, PSK,
  session keys, provisioned Wi-Fi credentials, keys or secrets held by the TEE
  disclosed to the REE).
- **Medium:** remote crash or reboot (DoS) before authentication;
  out-of-bounds read that leaks memory to the peer; cryptographic weaknesses
  with a practical attack path.
- **Low:** DoS that needs an authenticated peer; hardening gaps; bugs reachable
  only by trusted application code.

## Anything to leave alone

- Invalid arguments passed by the application (NULL pointers, wrong sizes)
  to public APIs, unless the API documents that it validates them. This does
  not cover what the REE passes to `esp_tee` secure services.
- Options that are insecure by design when enabled (for example
  `CONFIG_ESP_TLS_INSECURE`, `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`).
- Certificate validity dates: mbedTLS checks them only with
  `CONFIG_MBEDTLS_HAVE_TIME_DATE`, which is off by default, and the emulator
  clock is not real time.
- The public test keys and certificates shipped with examples, and the
  harness's own keys: the signing key `/opt/oss-scanner/app_signing.pem` and
  the test CA and server key in `/opt/oss-scanner/ota_tls/`.
- With signed apps but no hardware Secure Boot (`ota_client`), ESP-IDF
  checks signatures on OTA update only. At boot the bootloader checks only
  the appended SHA-256, and skips that while a debugger is attached. Both
  are documented behaviour of that configuration, not bypasses.
- Asserts and aborts that only trusted callers can trigger.
- A crash or hang of the TEE triggered from the REE: the REE already controls
  whether the device runs.

## Reports

Include a reproducer that runs in this image (a script driving
`run_emu.sh` plus any host-side peer), the chip(s) it reproduces on, the
decoded backtrace, and a patch as a `git diff` against the scanned commit.
