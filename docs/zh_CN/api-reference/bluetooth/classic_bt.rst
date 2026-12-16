经典蓝牙\ :sup:`®`
===============================

:link_to_translation:`en:[English]`

**经典蓝牙 API** 提供音频流传输、设备通信以及通过串口规范进行数据交换等功能。它支持多种蓝牙规范，适用于无线音频、远程控制和数据传输等场景。

有关使用概念、配置指导和应用示例，请参阅 :doc:`经典蓝牙 API 指南 <../../api-guides/classic-bt/index>`。

经典蓝牙 API 提供以下主要功能：

- 设备发现、数据传输和服务发现（**GAP**、**L2CAP** 和 **SDP**）
- 串行数据通信 (**SPP**)
- 对象推送 (**OPP**)
- 高质量音频流传输 (**A2DP**)
- 媒体播放控制 (**AVRCP**)
- 免提通话支持 (**HFP**)
- 输入设备连接（**HID Host** 和 **HID Device** 角色）
- 个人区域网络 (**PAN**)

----

经典蓝牙 API 在 ESP-IDF 中分为以下部分：

**核心规范和协议**

- :doc:`Bluetooth GAP <esp_gap_bt>`

  **通用访问规范 (GAP)：** 设备发现、配对及安全管理

- :doc:`Bluetooth L2CAP <esp_l2cap_bt>`

  **逻辑链路控制与适配协议 (L2CAP)：** 数据多路复用和通道管理

- :doc:`Bluetooth SDP <esp_sdp>`

  **服务发现协议 (SDP)：** 发现远程设备的服务和属性

**通信规范**

- :doc:`Bluetooth SPP <esp_spp>`

  **串口规范 (SPP)：** 通过蓝牙模拟串行通信通道进行数据交换

- :doc:`Bluetooth OPP <esp_opp>`

  **对象推送规范 (OPP)：** 在蓝牙设备之间推送 vCard 等对象

**音频与媒体规范**

- :doc:`Bluetooth A2DP <esp_a2dp>`

  **高级音频分发规范 (A2DP)：** 高质量音频流传输（源和接收端）

- :doc:`Bluetooth AVRCP <esp_avrc>`

  **音视频远程控制规范 (AVRCP)：** 媒体播放控制，包括 passthrough 命令、音量控制、媒体元数据和封面图片

**免提规范 (HFP)**

- :doc:`Bluetooth HFP Define <esp_hf_defs>`：HFP 角色共享的核心定义
- :doc:`Bluetooth HFP Client <esp_hf_client>`：实现免提单元角色（例如耳机、车载套件）
- :doc:`Bluetooth HFP AG <esp_hf_ag>`：实现音频网关角色（例如手机）

**人机接口设备规范 (HID)**

- :doc:`Bluetooth HID Device <esp_hidd>`：实现设备角色，如键盘、鼠标或游戏手柄
- :doc:`Bluetooth HID Host <esp_hidh>`：实现主机角色，用于连接远程 HID 设备

**个人区域网络规范 (PAN)**

- :doc:`Bluetooth PAN <esp_pan>`：基于 BNEP 的组网，支持 PANU、NAP 和 GN 角色

每个部分通常包含 **概述**、**应用示例** 和 **API 参考**，涵盖用途、主要功能、示例用法及详细 API 文档。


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
