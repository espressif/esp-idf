Bluetooth® Classic L2CAP API
============================

Overview
--------

The Bluetooth Classic L2CAP (Logical Link Control and Adaptation Protocol) API provides functions for data transmission between Bluetooth devices. It supports both client and server roles, so applications can create L2CAP connections for reliable, high-throughput communication.

Application Examples
--------------------

- :example:`bluetooth/bluedroid/classic_bt/bt_l2cap_server` demonstrates how to use L2CAP APIs to create an L2CAP server and wait for a remote L2CAP client to discover and connect to it.

- :example:`bluetooth/bluedroid/classic_bt/bt_l2cap_client` demonstrates how to use L2CAP APIs to create an L2CAP client.

API Reference
-------------

.. include-build-file:: inc/esp_l2cap_bt_api.inc
