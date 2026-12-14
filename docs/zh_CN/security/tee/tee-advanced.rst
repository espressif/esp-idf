ESP-TEE：进阶主题
=================

:link_to_translation:`en:[English]`

.. _tee-detailed-architecture:

详细架构
--------

{IDF_TARGET_NAME} 上的 ESP-TEE 框架利用 RISC-V 架构的固有特性，以及乐鑫专有的硬件外设（如下所示），实现系统隔离，并构建安全的执行环境。

- RISC-V CPU 的固有特性

  * 机器 (M) 和用户 (U) 特权级
  * 物理存储器保护 (PMP)
  * 物理存储器属性 (PMA)

- 乐鑫专有硬件

  * 访问权限管理 (APM) 外设

{IDF_TARGET_NAME} SoC 能够通过这些组件把芯片的硬件资源（内部存储器、外部存储器和外设）和软件资源划分为两种模式，即机器 (M) 模式和用户 (U) 模式。CPU 可以在这两种模式之间切换：TEE 在特权级较高的 M 模式下运行，REE 在特权级较低的 U 模式下运行。

    .. figure:: ../../../_static/esp_tee/esp_tee_arch.png
        :align: center
        :scale: 90%
        :alt: {IDF_TARGET_NAME} 的 ESP-TEE 架构
        :figclass: align-center

        ESP-TEE：{IDF_TARGET_NAME} 架构

启动流程
^^^^^^^^

启用 ESP-TEE 后，:doc:`应用程序启动流程 <../../api-guides/startup>` 会略有改动。复位后，二级引导加载程序从启动设备加载 TEE 镜像和应用程序镜像，然后将控制权交给 TEE。TEE 完成存储器、中断和外设访问的配置后，再切换到 U 模式下的 REE，执行应用程序镜像。


    .. figure:: ../../../_static/esp_tee/esp_tee_boot_seq.png
        :align: center
        :scale: 65%
        :alt: {IDF_TARGET_NAME} 的 ESP-TEE 启动顺序
        :figclass: align-center

        ESP-TEE：{IDF_TARGET_NAME} 启动顺序

隔离：硬件
^^^^^^^^^^

RISC-V：特权级
~~~~~~~~~~~~~~

在 RISC-V 架构中，每个硬件线程 (hart) 都在特定的特权级下运行，该特权级由一个或多个控制状态寄存器 (CSR) 中的模式字段表示。这些特权级起到保护作用，将软件栈中的不同组件隔离开来。只要试图执行当前特权模式所禁止的操作，或访问该模式无权访问的资产，就会触发异常。M 模式拥有最高特权。在 M 模式下运行的代码通常默认可信，因为这类代码可以直接访问机器的底层实现。

更多信息请参阅 `《RISC-V 指令集手册》第二卷：特权架构 1.10 版 <https://docs.riscv.org/reference/isa/v1.10/_attachments/riscv-privileged.pdf>`_。

物理存储器保护 (PMP) 与物理存储器属性 (PMA) 检查器
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

{IDF_TARGET_NAME} 的 ESP-TEE 框架借助 RISC-V 架构的物理存储器保护 (PMP) 和物理存储器属性 (PMA) 检查器等特性，管理 TEE 和 REE 上下文中对系统存储器（内部 SRAM 和外部 flash）的访问。

PMP 单元允许 M 模式下的软件为所需的存储器区域配置访问权限（读、写、执行）。该机制依据系统预定义的策略，在 TEE 和 REE 之间实施资源隔离，确保访问控制安全可靠。

PMAC 单元提供额外的权限检查，进一步增强安全性，其中包括为所需的存储器区域配置存储器类型和自定义属性。

详情请参阅 *{IDF_TARGET_NAME} 技术参考手册* > *物理存储器保护* 和 *物理存储器属性 (PMA) 检查器* [`PDF <{IDF_TARGET_TRM_CN_URL}#riscvcpu>`__]。

访问权限管理 (APM)
~~~~~~~~~~~~~~~~~~

访问权限管理 (APM) 模块是 {IDF_TARGET_NAME} 的硬件外设，用于在系统存储器和外设两方面实现 TEE 与 REE 之间的隔离。它由两个主要部分组成：TEE 控制器和 APM 控制器，各自拥有专用寄存器。TEE 相关寄存器用于配置每个主机的安全模式（例如以主机身份访问存储器的 HP CPU 或 DMA），APM 相关寄存器用于指定每种安全模式的访问权限和访问地址范围。

对于 PMP 和 PMA 机制覆盖不到的场景，APM 可以加强系统隔离。PMP/PMA 的表项数量有限，而且这些机制无法管控低功耗内核或其他主机（例如 GDMA）的访问。

详情请参阅 *{IDF_TARGET_NAME} 技术参考手册* > *权限控制 (PMS)* [`PDF <{IDF_TARGET_TRM_CN_URL}#permctrl>`__]。

.. note::

  在 {IDF_TARGET_NAME} 上，访问权限管理 (APM) 与物理存储器保护 (PMP) 共同承担权限控制 (PMS) 的作用。

隔离：实体
^^^^^^^^^^

内部存储器 (SRAM)
~~~~~~~~~~~~~~~~~

HP SRAM 顶部的一块区域保留给 TEE，供其执行代码和存放运行时数据（包括栈和堆）。SRAM 内所有存储器区域的权限由 PMP 管理，并由 TEE 配置。

REE 存储器划分为 IRAM（代码：读/执行）和 DRAM（数据：读/写）两部分，该划分由 PMP 控制。
TEE 存储器同样划分为 IRAM 和 DRAM 两部分，但该划分由 PMA 强制执行。

    .. figure:: ../../../_static/esp_tee/esp_tee_memory_layout.png
        :align: center
        :scale: 80%
        :alt: {IDF_TARGET_NAME} 的 ESP-TEE 存储器映射
        :figclass: align-center

        ESP-TEE：{IDF_TARGET_NAME} 存储器映射

外部存储器 (flash)
~~~~~~~~~~~~~~~~~~

外部 flash 中的指定分区保留给 TEE，可用于多种用途，包括通过 XIP（就地执行）执行 TEE 代码、安全存储和 OTA 数据。PMS 保护这些分区免遭未授权访问：APM 模块保护 MMU 和 SPI1 控制器寄存器，PMP 保护缓存。

.. figure:: ../../../_static/esp_tee/esp_tee_flash_layout.png
    :align: center
    :scale: 80%
    :alt: {IDF_TARGET_NAME} 的 ESP-TEE flash 存储器映射
    :figclass: align-center

    ESP-TEE：{IDF_TARGET_NAME} flash 存储器映射

.. _tee-flash-prot-scope:

**flash 保护 - 虚拟访问与物理访问**

flash 存储器保护主要依靠两个关键接口：连接到 SPI0 的缓存和 SPI1 控制器。前者提供对 flash 存储器的虚拟访问，后者提供物理访问。默认情况下，缓存和 MMU 寄存器由 PMS 保护，从而阻止 REE 对 TEE 相关 flash 分区进行虚拟访问。

启用 :doc:`flash 加密 <../flash-encryption>` 后，REE 仍可通过 SPI1 访问 TEE 的 flash 区域，但读取操作返回的是加密数据。由于 REE 和 TEE 都无法直接访问 flash 加密密钥，攻击者无法通过直接读取推断 TEE 内容。

此外，启用 :ref:`安全启动 <secure_boot-guide>` 后，对 TEE 固件的任何未授权修改都会在启动期间被发现，导致签名验证失败。因此，flash 加密与安全启动的组合可以为大多数应用程序提供足够可靠的保护。
但请注意，虽然 TEE 固件的完整性受到保护，其他 TEE 分区（例如 :doc:`安全存储 <tee-sec-storage>`、:ref:`TEE OTA 数据 <tee-ota-data-partition>`）仍可能通过直接写入被修改。

若需要更强的隔离，可以启用 :menuitem:`CONFIG_SECURE_TEE_EXT_FLASH_MEMPROT_SPI1`。该选项会完全阻止 REE 通过 SPI1 访问所有 TEE flash 区域。启用后，所有 SPI flash 的读取、写入和擦除操作都会通过服务调用交由 TEE 处理。该选项提高了安全性，但会带来一定的性能开销。

下表列出使用 :doc:`分区 API <../../api-reference/storage/partition>` 以 256 字节为单位读写 1 MB 分区的大致耗时，说明 ESP-TEE 以及 :menuitem:`CONFIG_SECURE_TEE_EXT_FLASH_MEMPROT_SPI1` 配置带来的影响。

.. list-table:: flash 保护：性能影响
   :header-rows: 1

   * - 测试项
     - 读取 (ms)
     - 读取 Δ (ms)
     - 读取 Δ (%)
     - 写入 (ms)
     - 写入 Δ (ms)
     - 写入 Δ (%)
   * - 未启用 ESP-TEE
     - 262.01
     - —
     - —
     - 3394.23
     - —
     - —
   * - 已启用 ESP-TEE
     - 279.86
     - +17.85
     - +6.81%
     - 3415.64
     - +21.41
     - +0.63%
   * - ESP-TEE + SPI1 受保护
     - 359.73
     - +97.72
     - +37.33%
     - 3778.65
     - +384.42
     - +11.32%

外设
~~~~

以下外设由 APM 模块保护，仅 TEE 可以访问。REE 若直接访问这些外设，就会触发异常。来自 REE 的访问可能破坏系统安全，或干扰安全存储、证明等安全服务，因此需要保护这些外设。

.. list::

    - 访问权限管理 (APM) 外设
    - 中断控制器
    - TEE 安全存储所用的 eFuse 密钥块（发布模式）
    - 掉电检测器
    - 超级看门狗定时器 (SWDT)
    - 存储器访问监控
    - RISC-V 跟踪编码器
    :SOC_KEY_MANAGER_SUPPORT_KEY_DEPLOYMENT: - 密钥管理器和硬件唯一密钥 (HUK) 模块
    :SOC_AES_SUPPORTED: - AES 加速器
    :SOC_SHA_SUPPORTED: - SHA 加速器
    :SOC_ECC_SUPPORTED: - ECC 加速器
    :SOC_HMAC_SUPPORTED: - 基于哈希的消息认证码 (HMAC) 模块

.. note::

  以下外设将在后续版本中纳入保护：

    .. list::

      :SOC_MPI_SUPPORTED: - MPI 加速器 (RSA)
      :SOC_ECDSA_SUPPORTED: - ECDSA 加速器
      :SOC_DIG_SIGN_SUPPORTED: - 数字签名模块

固件
^^^^

TEE 固件主要在内部安全 SRAM 中加载和运行。由于 SRAM 容量有限，TEE 固件的一部分存放在专用的外部 flash 分区中，并在该分区中执行。该分区受到保护，REE 无法访问。TEE 固件负责安全地配置系统，确保内部存储器、外部存储器以及外设的隔离与保护。

系统初始化
~~~~~~~~~~

TEE 负责对 SoC 资源进行安全初始化，包括：

    * 设置 TEE 向量表、指定的安全中断，以及委托给 REE 的中断
    * 配置 TEE 与 REE 之间的隔离边界，具体包括：

        - 针对内部存储器 (I/DRAM) 和外部存储器 (flash) 的 RISC-V PMP/PMA
        - 针对外设（AES、SHA、eFuse、MMU 等）的 APM

    * 注册 TEE 堆

中断
~~~~

TEE 和 REE 各自拥有独立的向量表，其中有一个中断管脚专用于安全中断。TEE 中断的优先级始终高于 REE 中断。TEE 固件提供 API，用于注册针对特定外设的安全中断处理程序。

根据中断发生时所处的状态，中断可能在当前执行环境的向量表中处理，也可能触发特权级切换，交由另一执行环境的向量表处理。中断处理共有四种情形，如下表所示。

中断在另一执行环境中处理完成后，执行流程会返回到该中断发生时所在的执行环境。

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - 场景
     - 说明
   * - 在 TEE 中运行时发生的 TEE 中断
     - 陷入 TEE 的 M 模式异常处理程序
   * - 在 REE 中运行时发生的 REE 中断
     - 陷入 REE 的 U 模式异常处理程序
   * - 在 REE 中运行时发生的 TEE 中断
     - 陷入 TEE 的 M 模式异常处理程序，处理完成后返回 REE
   * - 在 TEE 中运行时发生的 REE 中断
     - 陷入 TEE 的 M 模式异常处理程序，跳转到 REE 的 U 模式异常处理程序，处理完成后返回 TEE

.. seqdiag::
    :caption: ESP-TEE：处理 REE 中发生的 TEE 中断
    :align: center

    seqdiag esp_tee_m_u_intr {
        activation = none;
        node_width = 120;
        node_height = 80;
        edge_length = 500;
        default_shape = roundedbox;
        default_fontsize = 12;

        REE  [label = "REE\n（用户模式）"];
        TEE  [label = "TEE\n（机器模式）"];

        === REE 中的 TEE 中断 ===
        REE -> REE[label = "REE 软件\n执行"];
        REE -> TEE [label = "TEE 中断", rightnote = "跳转到 M 模式\n异常处理程序"];
        TEE -> TEE [rightnote = "保存 U 模式上下文\n切换到 M 模式\n中断栈"];
        TEE -> TEE [label = "服务例程"];
        TEE -> REE [label = "返回 REE", rightnote = "恢复 U 模式上下文\n（mret 指令）"];
        REE -> REE[label = "REE 软件\n执行"];
    }


.. figure:: ../../../_static/esp_tee/esp_tee_intr_handling.png
    :align: center
    :alt: ESP-TEE：中断处理
    :figclass: align-center

    ESP-TEE：处理 TEE 中发生的 REE 中断


安全服务
--------

执行流程
^^^^^^^^

安全服务调用接口允许 REE 应用程序请求由 TEE 执行的可信操作，进而触发安全服务分发函数。分发函数解析输入参数，确定要调用的服务，然后把请求转发给相应的服务处理程序。

分发函数作为 TEE 的入口，负责管理安全服务调用。收到请求后，它处理输入参数并执行所请求的服务。

安全服务完成后，分发函数处理返回流程并触发特权级切换，在最初的调用点把控制权交还 REE。请注意，特权级切换属于安全服务分发函数前置处理和后置处理例程的一部分。

.. seqdiag::
    :caption: ESP-TEE：安全服务调用跟踪
    :align: center

    seqdiag esp_tee_ss_call_trace {
        activation = none;
        node_width = 120;
        node_height = 80;
        edge_length = 500;
        default_shape = roundedbox;
        default_fontsize = 12;


        REE  [label = "REE\n（用户模式）"];
        TEE  [label = "TEE\n（机器模式）"];

        === 安全服务调用接口 ===
        REE -> REE[label = "REE 软件\n执行"];
        REE -> TEE [label = "安全服务调用", rightnote = "（ecall 指令）\n跳转到 M 模式异常处理程序"];
        TEE -> TEE [leftnote = "保存 U 模式上下文\n切换到 M 模式栈\n禁用 U 模式中断委托"];
        TEE -> TEE [label = "安全服务\n执行"];
        TEE -> REE [label = "返回 REE", rightnote = "恢复 U 模式上下文\n启用 U 模式中断委托\n（mret 指令）"];
        REE -> REE[label = "REE 软件\n执行"];
    }

安全服务调用接口 API :cpp:func:`esp_tee_service_call` 的调用约定如下。

.. list-table:: 安全服务调用约定
   :widths: 15 20 40
   :header-rows: 1

   * - **参数**
     - **类型**
     - **说明**
   * - ``arg0``
     - ``uint8_t``
     - 输入：安全服务的输入参数个数
   * - ``arg1``
     - ``tee_secure_service_t``
     - 输入：安全服务 ID
   * - ``arg2``~``arg9``
     - ``uint32_t``
     - 输入：传给安全服务的参数
   * - ``val``
     - ``uint32_t``
     - 输出：安全服务的返回值

.. note::

    - 该 API 的 IRAM 安全变体 :cpp:func:`esp_tee_service_call_with_noniram_intr_disabled` 会在切换执行环境之前暂停调度器，并禁用所有不在 IRAM 中的中断。

    - 在通过 SPI1 总线访问 flash 等操作中，flash 缓存可能被禁用。此时必须这样处理，以避免多个实体同时访问 flash。


.. _custom-secure-services:

添加自定义安全服务
^^^^^^^^^^^^^^^^^^

要通过自定义服务调用扩展 ESP-TEE 框架，请按以下步骤操作。

1. 创建自定义服务调用表
~~~~~~~~~~~~~~~~~~~~~~~

新建一个组件，在其中声明服务调用，并创建一个 ``.yml`` 文件。

.. code-block:: bash

   touch <path/to/yml/file>/custom_srvcall.yml

按以下格式把自定义服务调用条目添加到 ``.yml`` 文件中：

.. code-block:: yaml

  secure_services:
  - family: <api_family>
    entries:
      - id: <service_call_number>
        type: custom
        function: <function_name>
        args: <arguments_count>

**示例条目**

.. code-block:: yaml

  secure_services:
    - family: example
      entries:
        - id: 300
          type: custom
          function: example_sec_serv_aes_op
          args: 5


- ``300``：唯一的服务调用编号
- ``custom``：自定义服务调用类型
- ``example_sec_serv_aes_op``：函数名
- ``5``：参数个数

请确保自定义服务调用编号不与 :component_file:`默认服务调用表<esp_tee/scripts/{IDF_TARGET_PATH_NAME}/sec_srv_tbl_default.yml>` 冲突。ESP-TEE 框架会同时解析自定义服务调用表和默认表，从而生成应用程序所需的头文件。

2. 定义服务调用实现
~~~~~~~~~~~~~~~~~~~

在 TEE 中定义与自定义服务调用对应的函数。REE 使用相应编号调用该服务时，就会执行此函数。

**示例实现**

.. code-block:: c

   int _ss_custom_sec_srv_op(void *arg)
   {
       // 执行预期任务
       return 0;
   }

函数名应带有 ``_ss_`` 前缀，前缀之后的部分必须与 ``.yml`` 文件中指定的名称一致。

作为参考，所有默认服务调用函数都定义在 :component_file:`此文件 <esp_tee/subproject/main/core/esp_secure_services.c>` 中。

3. 构建系统变更
~~~~~~~~~~~~~~~

**自定义组件级**

在第 1 步创建的组件中新建一个 CMake 文件（例如 ``custom_sec_srv.cmake``），并加入以下配置。

#. 把服务调用表追加到默认表

   .. code-block:: cmake

     idf_build_set_property(CUSTOM_SECURE_SERVICE_YAML ${CMAKE_CURRENT_LIST_DIR}/custom_srvcall.yml APPEND)

#. 设置自定义组件的目录和名称，以便 ``esp_tee`` 子项目使用

   .. code-block:: cmake

     get_filename_component(directory "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE DIRECTORY)
     idf_build_set_property(CUSTOM_SECURE_SERVICE_COMPONENT_DIR ${directory} APPEND)

     get_filename_component(name ${CMAKE_CURRENT_LIST_DIR} NAME)
     idf_build_set_property(CUSTOM_SECURE_SERVICE_COMPONENT ${name} APPEND)

#. 为自定义组件定义 ``CMakeLists.txt``

   .. code-block:: cmake

      idf_build_get_property(esp_tee_build ESP_TEE_BUILD)

      if(esp_tee_build)
      ## TEE 构建所用的头文件、源文件和依赖组件
      else()
      ## REE 构建所用的头文件、源文件和依赖组件
      endif()

      idf_component_register(...)

**项目级**

修改项目顶层的 ``CMakeLists.txt``，在调用 ``project()`` 命令之前包含 ``custom_sec_srv.cmake`` 文件。

.. code-block:: cmake

  include(<path/to/component>/custom_sec_srv.cmake)

  project(your_project_name)

.. note::

  详情请参阅 :example:`tee_basic <security/tee/tee_basic>` 示例。

单元测试
--------

ESP-TEE 框架使用 :doc:`ESP-IDF 中的 pytest <../../contribute/esp-idf-tests-with-pytest>` 框架，在目标设备上执行专用单元测试。测试应用程序的用例涵盖下列模块，位于 ``components`` 目录下的 :component:`esp_tee/test_apps`。

- 安全服务调用接口
- 中断与异常处理
- 特权级违规
- 密码学操作
- TEE OTA 更新
- 安全存储
- 证明

请按照 :ref:`本地测试 <run_the_tests_locally>` 中的步骤在本地运行测试。例如，假设你已经完成 ESP-IDF 环境配置，要使用全部可用的 ``sdkconfig`` 文件为 {IDF_TARGET_NAME} 运行 TEE 测试套件，请执行以下步骤。

.. code-block:: bash

  $ cd components/esp_tee/test_apps/tee_test_fw
  $ idf.py build
  $ pytest --target <target>
