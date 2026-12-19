HID Component API
=================

The ``esp_hid`` component provides a common Bluetooth Human Interface Device (HID) API for hosts and devices. Use ``esp_hidh.h`` for host operations, ``esp_hidd.h`` for device operations, and ``esp_hid_common.h`` for shared types. The available transports depend on the target and Bluetooth stack configuration.

Application Examples
--------------------

- :example:`bluetooth/esp_hid_host` demonstrates connecting to an HID device and receiving reports.
- :example:`bluetooth/esp_hid_device` demonstrates sending HID input reports from a device.

API Reference
-------------

.. include-build-file:: inc/esp_hid_common.inc

.. include-build-file:: inc/esp_hidh.inc

.. include-build-file:: inc/esp_hidd.inc
