规范和协议
===========

:link_to_translation:`en:[English]`

在蓝牙技术中，规范和协议具有不同的作用：

- **规范 (Profile)**：定义应用功能和交互流程，通常基于一个或多个协议实现，例如设备发现、音频流传输、语音通话和串行数据通信。
- **协议 (Protocol)**：提供通信机制，例如数据传输、协议复用、服务发现或音频传输。

规范
----

下表列出 ESP-Bluedroid 支持的经典蓝牙规范：

.. list-table::
    :header-rows: 1

    * - 规范
      - 支持角色
      - 主要功能
      - API
    * - GAP
      - —
      - 设备发现、连接建立和安全管理
      - :doc:`GAP API </api-reference/bluetooth/esp_gap_bt>`
    * - A2DP
      - Source, Sink
      - 音频流传输
      - :doc:`A2DP API </api-reference/bluetooth/esp_a2dp>`
    * - AVRCP
      - Controller, Target
      - 媒体远程控制
      - :doc:`AVRCP API </api-reference/bluetooth/esp_avrc>`
    * - HFP
      - 音频网关 (AG)、免提单元 (HF)
      - 免提语音通信
      - :doc:`HFP Client API </api-reference/bluetooth/esp_hf_client>`、:doc:`HFP AG API </api-reference/bluetooth/esp_hf_ag>`
    * - SPP
      - Server, Client
      - 串行数据通信
      - :doc:`SPP API </api-reference/bluetooth/esp_spp>`
    * - HID Device
      - Device
      - 作为键盘、鼠标等 HID 设备
      - :doc:`HID Device API </api-reference/bluetooth/esp_hidd>`
    * - HID Host
      - Host
      - 连接远程 HID 设备
      - :doc:`HID Host API </api-reference/bluetooth/esp_hidh>`
    * - PAN
      - PAN 用户 (PANU)、组网中心 (GN)、网络接入点 (NAP)
      - 通过蓝牙进行 IP 网络通信
      - :doc:`PAN API </api-reference/bluetooth/esp_pan>`
    * - OPP
      - Server, Client
      - 对象推送
      - :doc:`OPP API </api-reference/bluetooth/esp_opp>`

协议
----

下面介绍上述规范使用的主要协议。

**核心协议**

- **L2CAP（Logical Link Control and Adaptation Protocol，逻辑链路控制与适配协议）**：复用上层协议，并在经典蓝牙链路上提供通信信道。详见 :doc:`L2CAP API </api-reference/bluetooth/esp_l2cap_bt>`。
- **SDP（Service Discovery Protocol，服务发现协议）**：客户端通过 SDP 发现远程服务器提供的服务和属性。详见 :doc:`SDP API </api-reference/bluetooth/esp_sdp>`。

**音频和媒体**

- **AVDTP（Audio/Video Distribution Transport Protocol，音频/视频分发传输协议）**：通过 L2CAP 传输 A2DP 音频。
- **AVCTP（Audio/Video Control Transport Protocol，音频/视频控制传输协议）**：通过 L2CAP 控制信道传输 AVRCP 命令。ESP-Bluedroid 未启用 AVCTP 浏览信道。
- **SCO/eSCO (Synchronous Connection-Oriented or Extended Synchronous Connection-Oriented)**：承载 HFP 音频，不经过 L2CAP。

**数据和网络协议**

- **RFCOMM**：在 L2CAP 之上提供类似串口的连接，用于 SPP 和 HFP 信令。
- **BNEP（Bluetooth Network Encapsulation Protocol，蓝牙网络封装协议）**：通过 L2CAP 为 PAN 承载网络数据包。
- **OBEX（Object Exchange Protocol，对象交换协议）**：用于传输对象。OPP 的 OBEX 可以运行在 RFCOMM 或 L2CAP 之上。AVRCP 封面图通过 L2CAP 上的 OBEX 传输。
