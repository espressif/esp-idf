概述
=======

:link_to_translation:`en:[English]`

本文档介绍 ESP-IDF 中的经典蓝牙 (BR/EDR)，并说明如何根据应用场景选择相应的规范和示例。

经典蓝牙 (BR/EDR) 常用于音频流传输、语音通话和串行数据通信等应用。有关经典蓝牙与低功耗蓝牙的基本区别、芯片支持情况，以及 ESP-IDF 中主机和控制器的关系，请参阅 :doc:`蓝牙架构 <../bt-architecture/overview>`。

在 ESP-IDF 提供的主机实现中，只有 ESP-Bluedroid 支持经典蓝牙，同时也支持低功耗蓝牙。经典蓝牙默认处于关闭状态。如果使用 ESP 蓝牙控制器，控制器模式必须包含 ``BR/EDR``。

.. only:: SOC_ORCA_BREDR_CONTROLLER

   如需调整 BR/EDR 控制器的可选功能，可在 ``menuconfig`` 中配置。详见 :doc:`BR/EDR 控制器配置 <esp-bredr-controller-kconfig>`。

规范定义应用功能和交互流程，协议提供实现这些功能所需的通信机制。规范通常使用一个或多个协议实现。有关 ESP-Bluedroid 支持的经典蓝牙规范、协议、各规范支持的角色和对应 API，请参阅 :doc:`规范和协议 <profiles-protocols>`。

选择应用
--------

根据应用需求选择相应的规范和示例：

- **音频流传输**：使用 A2DP。ESP-Bluedroid 会随 A2DP 一并启用 AVRCP，AVRCP 不能单独启用。AVRCP 用于媒体控制。请参阅 :example:`A2DP Source <bluetooth/bluedroid/classic_bt/a2dp_source>` 和 :example:`A2DP Sink <bluetooth/bluedroid/classic_bt/a2dp_sink_stream>` 示例。
- **语音通话**：根据设备角色使用 HFP Client (HF) 或 HFP AG。请参阅 :example:`HFP Client <bluetooth/bluedroid/classic_bt/hfp_hf>` 和 :example:`HFP AG <bluetooth/bluedroid/classic_bt/hfp_ag>` 示例。
- **串行数据通信**：使用 SPP。Initiator 和 Acceptor 示例分别演示 Client 和 Server 角色。请参阅 :example:`SPP Initiator <bluetooth/bluedroid/classic_bt/bt_spp_initiator>` 和 :example:`SPP Acceptor <bluetooth/bluedroid/classic_bt/bt_spp_acceptor>` 示例。
- **人机接口设备**：使用 HID Device 实现 Device 角色，使用 HID Host 实现 Host 角色。请参阅 :example:`HID Mouse Device <bluetooth/bluedroid/classic_bt/bt_hid_mouse_device>` 和 :example:`HID Host <bluetooth/esp_hid_host>` 示例。ESP HID Host 示例支持经典蓝牙、低功耗蓝牙和双模运行。
- **个人区域网络**：根据网络角色使用 PANU、GN 或 NAP。请参阅 :example:`PANU <bluetooth/bluedroid/classic_bt/bt_pan_panu>`、:example:`GN <bluetooth/bluedroid/classic_bt/bt_pan_gn>` 和 :example:`NAP <bluetooth/bluedroid/classic_bt/bt_pan_nap>` 示例。
- **对象推送**：使用 OPP Client 发送对象，使用 OPP Server 接收对象。请参阅 :example:`OPP Client <bluetooth/bluedroid/classic_bt/bt_opp_client>` 和 :example:`OPP Server <bluetooth/bluedroid/classic_bt/bt_opp_server>` 示例。

更多经典蓝牙示例请参阅 :example:`经典蓝牙示例 <bluetooth/bluedroid/classic_bt>`。这些示例已包含所需的蓝牙配置。

后续阅读
--------

- :doc:`规范和协议 <profiles-protocols>`：经典蓝牙支持的规范、协议、各规范的角色和 API。
- :doc:`经典蓝牙 API <../../api-reference/bluetooth/classic_bt>`：经典蓝牙规范和协议。
- :doc:`蓝牙通用 API <../../api-reference/bluetooth/bt_common>`：经典蓝牙和低功耗蓝牙共用的初始化、启停和设备管理。
- :doc:`控制器接口 API <../../api-reference/bluetooth/controller_vhci>` 和 :example:`控制器 HCI UART 示例 <bluetooth/hci/controller_hci_uart>`：芯片仅作为控制器、主机运行在另一台设备上的场景。
