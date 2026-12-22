| Supported Targets | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | -------- | --------- | -------- | -------- | --------- |

# FTM Example

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Introduction
One of the ways in which WiFi enabled devices can measure their distance to the Access Point is by measuring Wi-Fi Round Trip Time (Wi-Fi RTT). Wi-Fi RTT is the time a WiFi signal takes to travel from Station to an AP. This time is proportional to the actual distance between them. Given the RTT, the distance can be calculated with below simple formula -

> distance = RTT * c / 2
> (Where c is the speed of light)

Wi-Fi RTT is calculated using a procedure called Fine Timing Measurement(FTM). During FTM procedure, a burst of Action frames is transmitted by one device(FTM Responder) to another(FTM Initiator) and each of them is ACK'ed. Hardware in both the devices mark time-of-arrival (TOA) and time-of-departure (TOD) of both Action frame and its ACK. In the end, the FTM Initiator collects the data for all pairs of Action frame and ACK and calculates RTT for each pair with below formula -

> RTT[i] = (T4[i] - T1[i]) - (T3[i] - T2[i]) Where
> T1[i] : TOD of i'th Action frame from Responder
> T2[i] : TOA of i'th Action frame at Initiator
> T3[i] : TOD of i'th ACK from Initiator
> T4[i] : TOA of i'th ACK at Responder

Average RTT is calculated over all such pairs to get a more accurate result.
Use this example to perform FTM between a Station and a SoftAP or en external AP that supports FTM Responder mode. Both Station and SoftAP need to be run on the supported ESP targets that support FTM and have it enabled.

## How to use example

With this example, users can scan for AP's that support FTM Responder role and perform FTM procedure with different configurations. Below steps show how to do this using 2 devices in Station and SoftAP mode.
First make sure that `WiFi FTM` is enabled in the project configuration menu (`idf.py menuconfig`). This option is located in `Component config -> Wi-Fi`. `FTM Initiator support` needs to be enabled on Station side and `FTM Responder support` needs to be enabled on SoftAP side, both are enabled by default. Furthermore for getting a detailed report on FTM sessions, enable `FTM Report logging` option in the `Example Configuration`.
Build and flash the example on a supported device to see below output -

```bash
 ==========================================================
 |                      Steps to test FTM                 |
 |                                                        |
 |  1. Use 'help' for detailed information on parameters  |
 |  2. Start SoftAP with command 'ap <SSID> <password>'   |
 |                          OR                            |
 |  2. Use 'scan' command to search for external AP's     |
 |  3. On second device initiate FTM with an AP using     |
 |     command 'ftm -I -s <SSID>'                         |
 ==========================================================
ftm>
```

Use `help` to get a list of available commands and options. Use `scan` command to scan for AP's that support FTM Responder mode. Before initiating FTM with an external AP, make sure that `FTM Responder` tag is visible in the respective scan result entry. Alternatively, start SoftAP on another device using `ap` command, it supports FTM Responder by default. If external FTM Initiators get a large error in distance readings with the SoftAP, note down the reading at zero distance in centimeters, say `cm0`. This distance can be offset using command `ftm -R -o <cm0>` to give accurate readings with the Initiator.

```bash
ftm> scan
I (476765) ftm_station: sta start to scan
ftm> I (478805) ftm_station: [Abeeys Palace][rssi=84]
I (478805) ftm_station: [privateproperty][rssi=76]
I (478805) ftm_station: [C904][rssi=69]
I (478815) ftm_station: [FTM][rssi=-94][FTM Responder]
I (478815) ftm_station: [Velop][rssi=-115]
I (478825) ftm_station: sta scan done
```

AP's that support FTM Responder mode can be seen in the scan results. Or setup a SoftAP on another device using the `ap` command -

```bash
ftm> ap FTM password
I (91271) ftm_ap: Starting SoftAP with FTM Responder support, SSID - FTM, Password - password
ftm>
```

Issue `ftm -I` to initiate a session with default configuration of 32 FTM frames. For more configurations below options are available -
`ftm  [-I] [-c <0/3/8/16/24/32/64>] [-p <0-100 (x 100 mSec)>] [-s SSID] [-V] [-P] [-l <-5..24>]`
Where -
* `-I` OR `--ftm_initiator`:  FTM Initiator mode
* `-c` OR `--frm_count`: FTM frames to be exchanged (Valid values: 0=No preference, 8, 16, 24, 32, 64, default: 32). The value 3 is also accepted with `-P`; in PTP-compatible mode `frm_count` is validated but its burst layout is ignored.
* `-p` OR `--burst_period`: Periodicity of FTM bursts in 100's of milliseconds (0: No preference, default: 2)
* `-s` OR `--ssid=SSID`: SSID of AP that supports FTM Responder mode
* `-V` OR `--vendor_ie`: Initiator: collect the Vendor Specific IEs received during the session for later retrieval via `esp_wifi_ftm_get_vendor_data()`. Without this flag no vendor IEs are captured.
* `-P` OR `--ptp`: Request one PTP-compatible ASAP burst of 3 FTM frames as defined by IEEE 802.1AS-2020. The `frm_count` burst layout and off-channel defaults are ignored; the responder may grant fewer frames.
* `-l` OR `--log_sync_intvl`: PTP sync interval as log base 2 of seconds (IEEE 802.1AS-2020 Table 12-3). Selects the burst duration and Min Delta FTM requested by the initiator and granted by the responder. `-5` = 16 ms / 2.5 ms, `-4` = 32 ms / 5 ms, `-3` = 64 ms / 10 ms (default when `-P` is given without `-l`), `-2` and above = 128 ms / 20 ms. `0` is the 128 ms / 20 ms row, not "unset". Values below `-5` use the `-5` row. Only meaningful with `-P`.

### FTM Responder Vendor Specific IE

On the SoftAP (responder) side, a Vendor Specific IE can be attached to every FTM Action frame the responder composes. Register a callback with a fixed IE length, and unregister it when done:

`ftm -R [-V [-L <len>] [-F]] [-X] [-o <cm>] [-e|-d]`
Where -
* `-R` OR `--ftm_responder`: FTM Responder mode
* `-V` OR `--vendor_ie`: Register the responder callbacks. The request callback returns the default `WIFI_FTM_RESP_ACCEPT` without logging. The Vendor IE callback runs from the lmac TX path for every FTM frame the responder composes, filling the IE body with a simple 1..20 counting pattern followed by zero padding (after a 3-byte OUI 0xAA 0xBB 0xCC).
* `-L` OR `--vie_len`: Fixed Vendor Specific IE length in bytes (default 80, range `WIFI_FTM_VENDOR_IE_MIN_LEN`(5) .. `WIFI_FTM_VENDOR_IE_MAX_LEN`(100)).
* `-F` OR `--initial_only`: Attach the IE only to the initial FTM Response frame of the session (one per session, not one per burst). Without this flag, the IE is attached to every measurement frame the responder composes, the initial response included.
* `-X` OR `--unregister_vie`: Unregister both responder callbacks.
* `-o` OR `--offset`: T1 offset in cm for the FTM Responder.
* `-e` / `-d`: Restart SoftAP with FTM Responder enabled / disabled.

Currently FTM is only supported in below configuration -
1. Station as Initiator and SoftAP as Responder on supported ESP devices
2. Station as Initiator and an external AP that supports FTM in Responder mode
The first option should be preferred since ESP devices are self calibrated for high resolution measurement.

## Example Output
Example output of an FTM Procedure -

```bash
ftm> scan
I (356414) ftm_station: sta start to scan
I (358514) ftm_station: [DigitalFortress][rssi=114]
I (358524) ftm_station: [TEST][rssi=-96][FTM Responder]
I (358524) ftm_station: sta scan done
ftm> ftm -I -s TEST
Starting FTM with 18:fe:34:72:50:c9 on channel 1
I (391824) ftm_station: Starting FTM Initiator with Frm Count 32, Burst Period - 200mSec
W (391834) wifi:Starting FTM session in 0.200 Sec
W (393564) wifi:FTM session ends with 26 valid readings out of 31, Avg raw RTT: 49.218 nSec, Avg RSSI: -1
I (393564) ftm_station: Estimated RTT - 33 nSec, Estimated Distance - 5.07 meters
```

The final statement gives the average calculated RTT along with an estimated distance between the Station and the AP. This distance is measured by first adjusting the RTT with any physical analog delays and a calibration delta. Distances measured using RTT are not perfectly accurate, and are subjected to various errors like RF interference, multi-path, path loss, orientations etc.
The design requires line-of-sight with straightforward propagation path with no less than -70dBm RSSI for better results.
