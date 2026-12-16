Profiles and Protocols
========================

:link_to_translation:`zh_CN:[中文]`

In Bluetooth, profiles and protocols serve different purposes:

- **Profile**: Defines application functions and procedures, typically implemented on top of one or more protocols, such as device discovery, audio streaming, voice calls, and serial communication.
- **Protocol**: Provides a communication mechanism, such as data transport, protocol multiplexing, service discovery, or audio transport.

Profiles
--------

The following table lists the Bluetooth Classic profiles supported by ESP-Bluedroid:

.. list-table::
    :header-rows: 1

    * - Profile
      - Supported Roles
      - Main Function
      - API
    * - GAP
      - —
      - Device discovery, connection establishment, and security management
      - :doc:`GAP API </api-reference/bluetooth/esp_gap_bt>`
    * - A2DP
      - Source, Sink
      - Audio streaming
      - :doc:`A2DP API </api-reference/bluetooth/esp_a2dp>`
    * - AVRCP
      - Controller, Target
      - Media remote control
      - :doc:`AVRCP API </api-reference/bluetooth/esp_avrc>`
    * - HFP
      - Audio Gateway (AG), Hands-Free Unit (HF)
      - Hands-free voice communication
      - :doc:`HFP Client API </api-reference/bluetooth/esp_hf_client>`, :doc:`HFP AG API </api-reference/bluetooth/esp_hf_ag>`
    * - SPP
      - Server, Client
      - Serial data communication
      - :doc:`SPP API </api-reference/bluetooth/esp_spp>`
    * - HID Device
      - Device
      - Acts as an HID device, such as a keyboard or mouse
      - :doc:`HID Device API </api-reference/bluetooth/esp_hidd>`
    * - HID Host
      - Host
      - Connects to remote HID devices
      - :doc:`HID Host API </api-reference/bluetooth/esp_hidh>`
    * - PAN
      - PAN User (PANU), Group Network (GN), Network Access Point (NAP)
      - IP networking over Bluetooth
      - :doc:`PAN API </api-reference/bluetooth/esp_pan>`
    * - OPP
      - Server, Client
      - Object push
      - :doc:`OPP API </api-reference/bluetooth/esp_opp>`

Protocols
---------

The following are the main protocols used by the profiles listed above.

**Core protocols**

- **L2CAP (Logical Link Control and Adaptation Protocol)**: Multiplexes upper-layer protocols and provides communication channels over Bluetooth Classic links. See the :doc:`L2CAP API </api-reference/bluetooth/esp_l2cap_bt>`.
- **SDP (Service Discovery Protocol)**: Allows a client to discover services and attributes from a remote SDP server. See the :doc:`SDP API </api-reference/bluetooth/esp_sdp>`.

**Audio and media**

- **AVDTP (Audio/Video Distribution Transport Protocol)**: Transports A2DP audio over L2CAP.
- **AVCTP (Audio/Video Control Transport Protocol)**: Transports AVRCP commands over L2CAP on the control channel. ESP-Bluedroid does not enable the AVCTP browsing channel.
- **SCO/eSCO (Synchronous Connection-Oriented or Extended Synchronous Connection-Oriented)**: Carries HFP audio. It does not pass through L2CAP.

**Data and networking protocols**

- **RFCOMM**: Provides a serial-like connection over L2CAP for SPP and HFP signaling.
- **BNEP (Bluetooth Network Encapsulation Protocol)**: Carries network packets over L2CAP for PAN.
- **OBEX (Object Exchange Protocol)**: Transfers objects. OPP can use OBEX over RFCOMM or L2CAP. AVRCP cover art uses OBEX over L2CAP.
