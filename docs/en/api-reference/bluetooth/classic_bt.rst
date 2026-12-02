Bluetooth\ :sup:`®` Classic
===============================

:link_to_translation:`zh_CN:[中文]`

**Bluetooth Classic** provides APIs for audio streaming, device communication, and data exchange over the Serial Port Profile. It supports multiple Bluetooth profiles for use cases such as wireless audio, remote control, and data transmission.

For usage concepts, configuration guidance, and application examples, see :doc:`Bluetooth Classic API Guide <../../api-guides/classic-bt/index>`.

The Bluetooth Classic API provides the following main features:

- Device discovery, data transport, and service discovery (**GAP**, **L2CAP**, and **SDP**)
- Serial data communication (**SPP**)
- Object push (**OPP**)
- High-quality audio streaming (**A2DP**)
- Media playback control (**AVRCP**)
- Hands-free calling support (**HFP**)
- Input device connectivity (**HID Host** and **HID Device** roles)
- Personal area networking (**PAN**)

----

The Bluetooth Classic API in ESP-IDF is organized into the following parts:

**Core Profile and Protocols**

- :doc:`Bluetooth GAP <esp_gap_bt>`

  **Generic Access Profile (GAP):** Device discovery, pairing, and security management

- :doc:`Bluetooth L2CAP <esp_l2cap_bt>`

  **Logical Link Control and Adaptation Protocol (L2CAP):** Data multiplexing and channel management

- :doc:`Bluetooth SDP <esp_sdp>`

  **Service Discovery Protocol (SDP):** Discovers remote device services and attributes

**Communication Profiles**

- :doc:`Bluetooth SPP <esp_spp>`

  **Serial Port Profile (SPP):** Emulates a serial communication channel over Bluetooth for data exchange

- :doc:`Bluetooth OPP <esp_opp>`

  **Object Push Profile (OPP):** Pushes objects such as vCards and files between Bluetooth devices

**Audio and Media Profiles**

- :doc:`Bluetooth A2DP <esp_a2dp>`

  **Advanced Audio Distribution Profile (A2DP):** High-quality audio streaming (source and sink)

- :doc:`Bluetooth AVRCP <esp_avrc>`

  **Audio/Video Remote Control Profile (AVRCP):** Media playback control, including passthrough commands, volume control, media metadata, and cover art

**Hands-Free Profile (HFP)**

- :doc:`Bluetooth HFP Define <esp_hf_defs>`: Core definitions shared by HFP roles
- :doc:`Bluetooth HFP Client <esp_hf_client>`: Implements the hands-free unit role (e.g., headset, car kit)
- :doc:`Bluetooth HFP AG <esp_hf_ag>`: Implements the audio gateway role (e.g., mobile phone)

**Human Interface Device (HID)**

- :doc:`Bluetooth HID Device <esp_hidd>`: Implements the Device role for keyboards, mice, and game controllers
- :doc:`Bluetooth HID Host <esp_hidh>`: Implements the Host role for connecting to remote HID devices

**Personal Area Networking (PAN)**

- :doc:`Bluetooth PAN <esp_pan>`: BNEP-based networking with PANU, NAP, and GN roles

Each part typically includes an **Overview**, **Application Examples**, and **API Reference**, covering purpose, main functionality, sample usage, and detailed API documentation.


.. toctree::
   :maxdepth: 1
   :hidden:

   Bluetooth GAP <esp_gap_bt>
   Bluetooth L2CAP <esp_l2cap_bt>
   Bluetooth SDP <esp_sdp>
   Bluetooth SPP <esp_spp>
   Bluetooth OPP <esp_opp>
   Bluetooth A2DP <esp_a2dp>
   Bluetooth AVRCP <esp_avrc>
   Bluetooth HFP Define <esp_hf_defs>
   Bluetooth HFP Client <esp_hf_client>
   Bluetooth HFP AG <esp_hf_ag>
   Bluetooth HID Device <esp_hidd>
   Bluetooth HID Host <esp_hidh>
   Bluetooth PAN <esp_pan>
