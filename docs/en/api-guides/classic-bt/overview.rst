Overview
=============

:link_to_translation:`zh_CN:[中文]`

This document introduces Bluetooth Classic (BR/EDR) in ESP-IDF and helps you choose profiles and examples based on your application requirements.

Bluetooth Classic (BR/EDR) is commonly used for applications such as audio streaming, voice calls, and serial data communication. For a high-level comparison of Bluetooth Classic and Bluetooth LE, supported chips, and the relationship between the Host and Controller in ESP-IDF, see :doc:`Bluetooth Architecture <../bt-architecture/overview>`.

ESP-Bluedroid is the only Host implementation provided by ESP-IDF that supports Bluetooth Classic; it also supports Bluetooth LE. Bluetooth Classic is disabled by default. When using the ESP Bluetooth Controller, its mode must include ``BR/EDR``.

.. only:: SOC_ORCA_BREDR_CONTROLLER

   To change optional BR/EDR Controller features, configure them in ``menuconfig``. See :doc:`BR/EDR Controller Configuration <esp-bredr-controller-kconfig>`.

Profiles define application functions and procedures, and protocols provide the communication mechanisms required to implement them. A profile is typically implemented using one or more protocols. See :doc:`Profiles and Protocols <profiles-protocols>` for the Bluetooth Classic profiles and protocols supported by ESP-Bluedroid, the roles supported by each profile, and the corresponding APIs.

Choose an Application
---------------------

Choose a profile and example based on the application:

- **Audio streaming**: Use A2DP. ESP-Bluedroid enables AVRCP together with A2DP, and AVRCP cannot be enabled on its own. AVRCP provides media control. See the :example:`A2DP Source <bluetooth/bluedroid/classic_bt/a2dp_source>` and :example:`A2DP Sink <bluetooth/bluedroid/classic_bt/a2dp_sink_stream>` examples.
- **Voice calls**: Use HFP Client (HF) or HFP AG based on the device role. See the :example:`HFP Client <bluetooth/bluedroid/classic_bt/hfp_hf>` and :example:`HFP AG <bluetooth/bluedroid/classic_bt/hfp_ag>` examples.
- **Serial data communication**: Use SPP. The Initiator and Acceptor examples demonstrate the Client and Server roles, respectively. See the :example:`SPP Initiator <bluetooth/bluedroid/classic_bt/bt_spp_initiator>` and :example:`SPP Acceptor <bluetooth/bluedroid/classic_bt/bt_spp_acceptor>` examples.
- **Human interface devices**: Use HID Device for the Device role and HID Host for the Host role. See the :example:`HID Mouse Device <bluetooth/bluedroid/classic_bt/bt_hid_mouse_device>` and :example:`HID Host <bluetooth/esp_hid_host>` examples. The ESP HID Host example supports Bluetooth Classic, Bluetooth LE, and dual-mode operation.
- **Personal area networking**: Use PANU, GN, or NAP based on the network role. See the :example:`PANU <bluetooth/bluedroid/classic_bt/bt_pan_panu>`, :example:`GN <bluetooth/bluedroid/classic_bt/bt_pan_gn>`, and :example:`NAP <bluetooth/bluedroid/classic_bt/bt_pan_nap>` examples.
- **Object push**: Use OPP Client to send objects and OPP Server to receive objects. See the :example:`OPP Client <bluetooth/bluedroid/classic_bt/bt_opp_client>` and :example:`OPP Server <bluetooth/bluedroid/classic_bt/bt_opp_server>` examples.

For more Bluetooth Classic examples, see :example:`Bluetooth Classic examples <bluetooth/bluedroid/classic_bt>`. These examples include the required Bluetooth configuration.

Where to Go Next
----------------

- :doc:`Profiles and Protocols <profiles-protocols>`: Supported Bluetooth Classic profiles and protocols, the roles supported by each profile, and their APIs.
- :doc:`Bluetooth Classic API <../../api-reference/bluetooth/classic_bt>`: Bluetooth Classic profiles and protocols.
- :doc:`Bluetooth Common API <../../api-reference/bluetooth/bt_common>`: Initialization, enabling and disabling, and device management shared by Bluetooth Classic and Bluetooth LE.
- :doc:`Controller Interface API <../../api-reference/bluetooth/controller_vhci>` and :example:`Controller HCI UART example <bluetooth/hci/controller_hci_uart>`: Controller-only use cases where the Host runs on another device.
