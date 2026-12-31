# MACsec Driver Architecture

The MACsec driver implements IEEE 802.1AE frame protection in software. It does
not depend on 802.1X or MKA. Its API is private.

## SA lifecycle

```
install (staged) -> enable -> disable -> delete
```

- `esp_eth_macsec_install_{rx,tx}_sa()` stages an SA. The datapath uses it only
  after it is enabled.
- Disabling an SA keeps its key and packet number (PN) state.
- An SA must be disabled before it is deleted. Delete waits for in-flight
  datapath users before it destroys the key.
- Only the control plane retires an SA. Receiving traffic on a new AN does not
  affect older SAs, so old and new SAs can overlap during rollover.
- Enabling a TX SA makes it the active one. Disabling the active TX SA selects
  another enabled TX SA, if there is one.

The driver has eight SA slots: four ANs in each direction. TX and RX SAs are
independent and can use different SAKs for the same AN.

## Packet numbers and nonces

Each TX SA has its own next PN. Each RX SA has its own lowest acceptable PN,
highest received PN and replay bitmap.

The GCM nonce is `SCI (8 bytes) || PN (4 bytes, big-endian)`, so a PN must never
repeat for the same SAK and SCI:

- Two live SAs cannot use the same SAK and SCI, even with different ANs or
  directions.
- TX reserves the PN before encryption. A failed transform consumes its PN.
- TX uses PN `0xffffffff` once, then the SA is exhausted. It never wraps.
- PN setters reject decreases. Only `CONFIG_ETH_MACSEC_TEST_ENABLE` builds can
  force a PN.

Deleting an SA also deletes its PN history. To reinstall the same SAK and SCI,
the control plane must choose an initial PN above every PN already used with
them. After PN exhaustion, a new SAK is required.

## Replay protection

Replay state is updated only after a frame authenticates.

- Window 0 requires strictly increasing PNs.
- Window N (up to 63) also accepts unseen PNs up to N - 1 behind the highest
  received PN. Duplicates are rejected.
- With replay protection disabled, only the lowest acceptable PN is enforced.
  This floor advances while protection is enabled, so disabling protection on a
  live SA keeps the floor reached so far.

## SecTAG

The driver supports explicit SCI (the default) and implicit SCI. Use implicit
SCI only when both peers have agreed on the SCI. Frames with the ES or SCB bit
set are rejected.

The additional authenticated data covers the DA, SA, SecTAG and any cleartext
bytes before the confidentiality offset.

## Concurrency

- `key_lock` serializes control-plane changes and replay state.
- Each slot has a mutex for its crypto context.
- The datapath holds a slot reference during crypto. Delete and deinit wait for
  these references, and deinit first blocks new ones.
- Statistics have their own mutex, because 64-bit atomics are not lock-free on
  32-bit targets.
- Keys are zeroized before their memory is released.

## Crypto backend

With Mbed TLS 4 the driver uses PSA Crypto, otherwise the Mbed TLS GCM API. Both
support GCM-AES-128 and GCM-AES-256. ESP-IDF builds PSA with exclusive buffers,
so in-place frames go through a temporary buffer, which is zeroized after use.

## Limitations

- RX SAs are looked up by AN only, so the driver supports one receive secure
  channel (one peer) at a time.
- Frames must not include the FCS. The MAC driver must strip it.
