概述
======

:link_to_translation:`en:[English]`


蓝牙\ :sup:`®` 无线技术是一种短距离通信标准，主要分为两种类型：

- **经典蓝牙：** 针对连续、高吞吐量的数据传输，例如音频传输。
- **低功耗蓝牙 (Bluetooth LE)：** 针对低功耗、间歇性的数据传输，例如传感器和可穿戴设备。

.. only:: SOC_BT_CLASSIC_SUPPORTED

    {IDF_TARGET_NAME} 支持双模蓝牙，即同时支持经典蓝牙和低功耗蓝牙。


芯片蓝牙支持情况
------------------

下表总结了 ESP-IDF 中支持蓝牙的 ESP 芯片及其蓝牙类型支持情况。

.. list-table::
    :header-rows: 1

    * - 芯片
      - 经典蓝牙 (BR/EDR)
      - 低功耗蓝牙 (LE)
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


蓝牙协议栈
-----------

蓝牙协议栈是一种分层通信架构，定义了蓝牙设备如何发现彼此、建立连接并交换数据。协议栈分为控制器 (Controller) 和主机 (Host)，两者通过 HCI（主机控制器接口）通信。


**控制器**

控制器通常包括以下组件：

- **PHY（物理层）：** 负责收发蓝牙射频信号。

- **基带：** 负责时序和数据包处理。

- **链路层：** 负责建立和维护蓝牙链路，以及传输数据。

具体实现和支持的功能取决于蓝牙类型和芯片。


**主机**

主机包括以下协议和规范：

- **GAP（通用访问规范）：** 负责设备发现、连接建立和设备角色管理。

- **L2CAP（逻辑链路控制与适配协议）：** 负责复用上层协议并传输数据。

- **ATT/GATT（属性协议/通用属性规范）：** 用于低功耗蓝牙中的基于属性的数据交换。

- **SMP（安全管理协议）：** 用于低功耗蓝牙中的配对和安全管理。

- **SDP（服务发现协议）：** 用于经典蓝牙中的服务发现。

主机和控制器通常运行在同一颗芯片上。此时 ESP-IDF 通过 VHCI（虚拟主机控制器接口）连接两者。芯片也可以只作为控制器，由另一台设备上的主机控制。


ESP-IDF 主机实现
----------------

ESP-IDF 提供 ESP-Bluedroid 和 ESP-NimBLE 两种主机实现。默认主机是 ESP-Bluedroid。与 ESP-Bluedroid 相比，ESP-NimBLE 占用的堆和 flash 存储空间更少。

.. only:: SOC_BT_CLASSIC_SUPPORTED

   ESP-Bluedroid 支持经典蓝牙和低功耗蓝牙。ESP-NimBLE 仅支持低功耗蓝牙。

.. only:: not SOC_BT_CLASSIC_SUPPORTED

   在 {IDF_TARGET_NAME} 上，ESP-Bluedroid 和 ESP-NimBLE 都仅支持低功耗蓝牙。

.. only:: SOC_BLE_SUPPORTED

   两种主机的区别见 :doc:`低功耗蓝牙概述 <../ble/overview>`。主要功能的支持状态见 :doc:`ESP 主机主要功能支持状态 <../ble/host-feature-support-status>`。


蓝牙运行环境
--------------

蓝牙主机启用后，主机运行在 FreeRTOS 任务中。ESP-Bluedroid 将主机处理分配到多个任务，ESP-NimBLE 使用一个主机任务。


相关文档
--------

.. only:: SOC_BLE_SUPPORTED

   - 低功耗蓝牙入门和应用示例见 :doc:`低功耗蓝牙快速入门 <../ble/get-started/ble-introduction>`。

.. only:: SOC_BT_CLASSIC_SUPPORTED

   - 经典蓝牙的应用和协议（包括音频、串口通信和免提功能）见 :doc:`规范和协议 <../classic-bt/profiles-protocols>`。

.. only:: SOC_BLE_MESH_SUPPORTED

   - 低功耗蓝牙 Mesh 见 :doc:`ESP-BLE-MESH <../esp-ble-mesh/ble-mesh-index>`。

.. only:: SOC_BLE_AUDIO_SUPPORTED

   - 低功耗蓝牙音频见 :doc:`蓝牙低功耗音频 <../esp-ble-audio/ble-audio-index>`。


.. |supported| image:: ../../../_static/ble/feature_status/supported.svg
   :class: align-center
   :width: 65px
   :height: 20px
.. |unsupported| image:: ../../../_static/ble/feature_status/unsupported.svg
   :class: align-center
   :width: 79px
   :height: 20px
