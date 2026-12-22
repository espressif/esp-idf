| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-P4 | ESP32-S2 | ESP32-S3 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | -------- | -------- | -------- |

# lwIP Filtered Host (anti-nmap) example

Demonstrates `LWIP_HOOK_IP4_OUTPUT` / `LWIP_HOOK_IP6_OUTPUT` as a small
**egress filter**: the device suppresses replies that port scanners use to
classify closed ports.

| Outbound packet | Stealth ON (default) | Effect on nmap |
| --------------- | -------------------- | -------------- |
| TCP RST | dropped | TCP ports look **filtered** instead of **closed** |
| ICMPv4 Destination Unreachable | dropped | UDP / some probes look **filtered** |
| ICMPv6 Destination Unreachable | dropped | same for IPv6 (NDP / echo are **not** dropped) |

The app joins Wi-Fi (or Ethernet) and runs a TCP echo server on one port
(default **3333**). That port stays **open**; everything else should look
filtered while stealth mode is enabled.

This is a teaching demo, not a full firewall. It does not hide an open port,
stop application-layer probes, or replace input filtering.

## Configure

```
idf.py menuconfig
```

* **Example Connection Configuration** — Wi-Fi SSID/password or Ethernet.
* **Example Configuration**
  * `Drop outbound TCP RST and ICMP unreachable` — stealth mode (default: y).
  * `Demo TCP listen port` — port that should appear open (default: 3333).

Disable stealth mode and rebuild for an A/B comparison with normal stack
behaviour.

## Build and flash

```
idf.py -p PORT flash monitor
```

Note the station IPv4 address printed after connect, e.g. `192.168.1.42`.

## Scan with nmap (from a PC on the same LAN)

Install [nmap](https://nmap.org/), then run a SYN scan of a few ports including
the open demo port and some closed ones:

```
nmap -sS -p 22,80,3333,9999 192.168.1.42
```

### Expected result with stealth ON

```
PORT     STATE    SERVICE
22/tcp   filtered ssh
80/tcp   filtered http
3333/tcp open     unknown
9999/tcp filtered abyss
```

On the device monitor, when nmap hits closed ports, you should see lines such as:

```
I (...) filtered_host: drop IPv4 TCP RST
```

### Expected result with stealth OFF

Rebuild with stealth disabled. The same scan typically reports closed ports as
`closed` (RST received), and the device will **not** log RST drops.

### Optional UDP check

```
nmap -sU -p 53,123,9999 192.168.1.42
```

With stealth ON, ICMP port-unreachable replies are dropped so UDP ports tend to
show as `filtered` / `open|filtered` rather than clearly `closed`.

## How the hook is wired

Project `CMakeLists.txt` sets `ESP_IDF_LWIP_HOOK_FILENAME` to `lwip_hooks.h`,
which defines `LWIP_HOOK_IP4_OUTPUT` / `LWIP_HOOK_IP6_OUTPUT`. The filter logic
lives in `main/lwip_hooks.c`. Drop = return `ERR_RTE` and **do not** free the
pbuf (lwIP callers free it).

See also `protocols/sockets/lwip_output_hooks` for a simpler hook logging demo,
and the [lwIP API guide](https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/lwip.html#customized-lwip-hooks).
