| Supported Targets | ESP32 | ESP32-P4 | ESP32-S31 |
| ----------------- | ----- | -------- | --------- |

# Ethernet Security Session Example

> **Experimental feature:** Ethernet 802.1X and MACsec require
> `CONFIG_IDF_EXPERIMENTAL_FEATURES`, which this example enables in
> `sdkconfig.defaults`. The API may change in future ESP-IDF releases.

This example secures an Ethernet link with IEEE 802.1X authentication, MACsec, or
both, using the `esp_eth_security_session.h` API.

To test against hostapd or change settings at runtime, use the
console example (`eth_802_1x_console`).

## Configure the project

Run `idf.py menuconfig`.

Under **Ethernet Configuration**, select your board's Ethernet: the internal EMAC
with its PHY and pins (the defaults match the chip's Espressif development board),
or an SPI Ethernet module.

Under **Ethernet Security Example Configuration**, select the security mode:

| Mode | Result |
| --- | --- |
| 802.1X EAP only | EAP opens the port; traffic is not encrypted |
| MKA-PSK + MACsec | A pre-shared CAK/CKN establishes MACsec |
| 802.1X EAP-derived MKA + MACsec | EAP authenticates first, then its keys establish MACsec |

The example has no default credentials and fails at startup until the required
ones are set:

- **EAP modes:** the EAP identity, the exact server FQDN, and the trusted CA in
  `main/certs/ca.pem`.
  - PEAP and EAP-TTLS also need the inner username and password.
  - EAP-TLS also needs `main/certs/client.pem` and `main/certs/client.key`. These
    are optional for PEAP and EAP-TTLS.
- **MKA-PSK:** the CAK and CKN, in hex.

The menu also sets automatic or manual EAP start, integrity-only protection, the
replay window and the MKA priority.

> **Warning:** Do not commit passwords, CAKs or private keys. This example keeps
> them in `sdkconfig` and in the firmware image only for simplicity. A product
> should load them from protected storage.

## Build and flash

```bash
idf.py set-target <chip>
idf.py -p PORT flash monitor
```

The `sdkconfig.ci.*` files are build profiles for other option combinations. Keep
`sdkconfig.defaults` first in the list so that the board defaults also apply:

```bash
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ci.mka_psk" set-target <chip> build
```

## How it works

Setup:

1. Create the `esp_netif` and install the Ethernet driver.
2. Create the session for the driver with `esp_eth_security_session_new()`.
3. Pass the sublayer configuration to
   `esp_eth_security_session_configure_sublayer()`, then create the sublayer with
   `esp_eth_sublayer_new()`.
4. Add an interface with `esp_eth_sublayer_vlan_add()` and attach the netif to it.
5. Start Ethernet.

Teardown:

1. Call `esp_eth_security_session_quiesce()`.
2. Stop Ethernet and wait for `ETHERNET_EVENT_STOP`.
3. Destroy the netif, then delete the sublayer, then the session.
4. Uninstall the Ethernet driver.

If both security options are disabled, the example uses the ordinary
`esp_eth_new_netif_glue()` path.

### Wait for READY

Use the network only after the session is ready. Until then, only EAPOL frames
pass. `ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS` is not enough: in the EAP-derived MKA
mode, MKA and MACsec still have to complete.

Security events can be merged, so use them as a trigger and read the current
state with `esp_eth_security_session_get_status()`, as this example does.
