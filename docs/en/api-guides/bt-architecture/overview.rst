Overview
=============

:link_to_translation:`zh_CN:[中文]`


Bluetooth\ :sup:`®` wireless technology is a short-range communication standard. It is categorized into two primary types:

- **Bluetooth Classic:** Optimized for continuous, high-throughput data streaming, such as audio transmission.
- **Bluetooth Low Energy (Bluetooth LE):** Designed for low-power, intermittent data transmission, such as in sensors and wearables.

.. only:: SOC_BT_CLASSIC_SUPPORTED

   {IDF_TARGET_NAME} supports dual-mode Bluetooth, that is, both Bluetooth Classic and Bluetooth LE.


Bluetooth Capability by Chip
----------------------------

The following table summarizes the ESP chips that support Bluetooth in ESP-IDF, and their support for Bluetooth types.

.. list-table::
    :header-rows: 1

    * - Chip Series
      - Bluetooth Classic (BR/EDR)
      - Bluetooth LE
    * - ESP32
      - |supported|
      - |supported|
    * - ESP32-S3
      - |unsupported|
      - |supported|
    * - ESP32-S31
      - |supported|
      - |supported|
    * - ESP32-C2
      - |unsupported|
      - |supported|
    * - ESP32-C3
      - |unsupported|
      - |supported|
    * - ESP32-C5
      - |unsupported|
      - |supported|
    * - ESP32-C6
      - |unsupported|
      - |supported|
    * - ESP32-C61
      - |unsupported|
      - |supported|
    * - ESP32-H2
      - |unsupported|
      - |supported|
    * - ESP32-H4
      - |unsupported|
      - |supported|


Bluetooth Protocol Stack
------------------------

The Bluetooth protocol stack is a layered communication architecture that defines how Bluetooth devices discover each other, establish connections, and exchange data. It consists of the Controller Stack and the Host Stack, which communicate through the HCI (Host Controller Interface).


**Controller Stack**

The Controller Stack typically includes the following components:

- **PHY (Physical Layer):** Transmits and receives Bluetooth radio signals.

- **Baseband:** Manages timing and packet processing.

- **Link Layer:** Manages Bluetooth link establishment, maintenance, and data transmission.

The specific implementation and supported features depend on the Bluetooth type and chip.


**Host Stack**

The Host Stack includes the following protocols and profiles:

- **GAP (Generic Access Profile):** Manages device discovery, connection establishment, and device roles.

- **L2CAP (Logical Link Control and Adaptation Protocol):** Multiplexes and transports data for upper-layer protocols.

- **ATT/GATT (Attribute Protocol/Generic Attribute Profile):** Used by Bluetooth LE for attribute-based data exchange.

- **SMP (Security Manager Protocol):** Used by Bluetooth LE for pairing and security.

- **SDP (Service Discovery Protocol):** Used by Bluetooth Classic for service discovery.

The Host and the Controller usually run on the same chip. In that case, ESP-IDF connects them through VHCI (Virtual Host Controller Interface). The chip can also run only as a Controller, with the Host on another device.


ESP-IDF Host Implementations
----------------------------

ESP-IDF provides two Host implementations: ESP-Bluedroid and ESP-NimBLE. ESP-Bluedroid is the default Host. ESP-NimBLE uses less heap and flash memory than ESP-Bluedroid.

.. only:: SOC_BT_CLASSIC_SUPPORTED

   ESP-Bluedroid supports Bluetooth Classic and Bluetooth LE. ESP-NimBLE supports Bluetooth LE only.

.. only:: not SOC_BT_CLASSIC_SUPPORTED

   On {IDF_TARGET_NAME}, ESP-Bluedroid and ESP-NimBLE support Bluetooth LE only.

.. only:: SOC_BLE_SUPPORTED

   :doc:`Bluetooth LE Overview <../ble/overview>` compares the two Hosts. :doc:`ESP Host Major Feature Support Status <../ble/host-feature-support-status>` lists the support status of major features on each Host.


Bluetooth Operating Environment
-------------------------------

When a Bluetooth Host is enabled, it runs in FreeRTOS tasks. ESP-Bluedroid distributes Host processing across multiple tasks, while ESP-NimBLE uses a single Host task.


Related Documents
-----------------

.. only:: SOC_BLE_SUPPORTED

   - For an introduction to Bluetooth LE and an application example, see :doc:`Bluetooth LE Get Started <../ble/get-started/ble-introduction>`.

.. only:: SOC_BT_CLASSIC_SUPPORTED

   - For Bluetooth Classic profiles and applications, including audio, serial communication, and hands-free functions, see :doc:`Profiles and Protocols <../classic-bt/profiles-protocols>`.

.. only:: SOC_BLE_MESH_SUPPORTED

   - For Bluetooth LE Mesh, see :doc:`ESP-BLE-MESH <../esp-ble-mesh/ble-mesh-index>`.

.. only:: SOC_BLE_AUDIO_SUPPORTED

   - For Bluetooth LE Audio, see :doc:`Bluetooth LE Audio <../esp-ble-audio/ble-audio-index>`.


.. |supported| image:: ../../../_static/ble/feature_status/supported.svg
   :class: align-center
   :width: 65px
   :height: 20px
.. |unsupported| image:: ../../../_static/ble/feature_status/unsupported.svg
   :class: align-center
   :width: 79px
   :height: 20px
