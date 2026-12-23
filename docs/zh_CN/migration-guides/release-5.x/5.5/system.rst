系统
======

:link_to_translation:`zh_CN:[中文]`

系统时间
--------

* ``{IDF_TARGET_NAME}/rtc.h`` 已弃用，应使用 ``esp_rtc_time.h`` 替代。

日志
----

**Log V2** 是 ESP-IDF v5.5 版本提供的增强型可选日志功能。它与 **Log V1** 完全兼容，项目无需修改即可继续使用 **Log V1**。开发者可以通过 Kconfig 选项 :ref:`CONFIG_LOG_VERSION` 启用 **Log V2**。未来的 ESP-IDF 版本可能默认使用 **Log V2**。

**特性**

- 集中化日志处理、可动态设置的格式参数和更高的灵活性。
- 消耗更多的栈和内存，但二进制文件体积更小（具体数据详见文档 `日志库 </api-reference/system/log.rst>`_）。
- **Log V2** 的特定功能（如动态设置格式、执行上下文检测）不能向后兼容 **Log V1**。

如需使用 ``esp_log_write`` （或 ``esp_log_writev``）函数，请替换为 ``esp_log`` （或 ``esp_log_va``），以减少一层嵌套调用。

日志处理程序 (``esp_log``) 支持内部格式化，因此无需手动构建格式。可以通过 ``ESP_LOG_LEVEL_LOCAL`` 简化以下代码。

.. code-block:: c

    #if ESP_LOG_VERSION == 2
        ESP_LOG_LEVEL_LOCAL(ESP_LOG_ERROR, OT_PLAT_LOG_TAG, format, args);
    #else
        if (LOG_LOCAL_LEVEL >= ESP_LOG_ERROR) {
            esp_log(ESP_LOG_CONFIG_INIT(ESP_LOG_ERROR), OT_PLAT_LOG_TAG, LOG_COLOR_E "E(%lu) %s:", esp_log_timestamp(), OT_PLAT_LOG_TAG);
            esp_log_va(ESP_LOG_CONFIG_INIT(ESP_LOG_ERROR), OT_PLAT_LOG_TAG, format, args);
            esp_log(ESP_LOG_CONFIG_INIT(ESP_LOG_ERROR), OT_PLAT_LOG_TAG, LOG_RESET_COLOR "\n");
        }
    #endif

预加密 OTA
------------

``pre_encrypted_ota`` 示例已移至 `idf-extra-components <https://github.com/espressif/idf-extra-components/tree/master/esp_encrypted_img/examples/pre_encrypted_ota>`__ 仓库。

.. only:: SOC_SPIRAM_SUPPORTED

    SPIRAM DMA 预留池
    -----------------

    启用 :ref:`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` 时，内部 DMA 预留池的能力优先级调整为：

    - **调整前**：中优先级 ``MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL``；低优先级 ``MALLOC_CAP_DEFAULT``。
    - **调整后**：中优先级 ``MALLOC_CAP_DMA``；低优先级 ``MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL``。

    请求 ``MALLOC_CAP_INTERNAL`` 但不包含 ``MALLOC_CAP_DMA`` 的分配（例如 FreeRTOS 任务栈和 TCB）不再优先使用预留池，仅在其他内部堆耗尽后才会使用。显式 ``MALLOC_CAP_DMA`` 请求仍会优先使用预留池。

    当 :ref:`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 为非 0 值时，``malloc()`` 优先尝试内部内存的那一轮现在会跳过仅以低优先级提供 ``MALLOC_CAP_DEFAULT`` 的堆：预留池，以及部分芯片上的 RTC RAM 和 SPM（例如 ESP32-P4 上的 SPM 和 RTC RAM）。以前会落在这些堆中的小块 ``malloc()`` 分配现在会优先放入 PSRAM；这些堆仅在 PSRAM 耗尽后才会被使用。必须位于内部存储器的 buffer 应使用 ``heap_caps_malloc()`` 并指定 ``MALLOC_CAP_INTERNAL`` 进行分配。

``extram_bss`` 链接器片段方案
------------------------------

``extram_bss`` 方案改由 ``esp_system`` 提供，不再依赖 Wi-Fi 组件的链接器片段。

如果工程或组件曾自行定义 ``[scheme:extram_bss]`` 来弥补该方案缺失的问题，升级时请删除自定义的片段定义，保留现有映射。否则，``ldgen`` 会因重复定义而报错。

如需保留自定义的放置规则，请为自定义方案改名，并更新相应的映射。
