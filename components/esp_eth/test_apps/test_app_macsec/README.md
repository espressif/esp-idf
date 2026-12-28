| Supported Targets | ESP32 | ESP32-P4 | ESP32-S31 |
| ----------------- | ----- | -------- | --------- |

# Ethernet MACsec Test

Regression tests for the software IEEE 802.1AE MACsec SecY backend: known-answer
vectors, integrity and confidentiality, SecTAG handling, replay protection and
key rotation.

The tests run the backend on synthetic contexts through the private helpers
enabled by `CONFIG_ETH_MACSEC_TEST_ENABLE`, so they need no Ethernet PHY or link
partner. They run on any board of a supported target and on ESP32 under QEMU.
