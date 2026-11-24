系统
====

:link_to_translation:`en:[English]`

复位原因
--------

``soc/reset_reasons.h`` 新增 ``soc_reset_level_t`` 与 ``soc_reset_get_level()``，可将 ``soc_reset_reason_t`` 分类为 CPU / Core / System / Chip。

TRM 中归类为 System Reset 的电源毛刺复位码已重命名为 ``RESET_REASON_SYS_PWR_GLITCH``；ESP32-H4 的第二路 ``0x19`` 命名为 ``RESET_REASON_SYS_RTC_PWR_GLITCH``。旧名仍以弃用宏形式保留。

在 ESP32-C61 上，复位码 ``0x19`` 现返回 ``ESP_RST_PWR_GLITCH``，不再返回 ``ESP_RST_BROWNOUT``；比较 ``ESP_RST_BROWNOUT`` 的代码需相应修改。

启用 :ref:`CONFIG_ESP_PHY_REDUCE_TX_POWER <CONFIG_ESP_PHY_REDUCE_TX_POWER>` 时，ESP32-C5 与 ESP32-S31 在电源毛刺复位后也会降低 PHY TX 功率。如需保持原 TX 功率，请关闭该选项。

FreeRTOS
--------

旧版 ``port_start_app_hook`` 已弃用，并将在 ESP-IDF v7.0 中移除。为保持原有执行顺序，请使用优先级为 ``999`` 的 ``ESP_PRE_SCHEDULER_HANDLER_REGISTER`` 处理函数替代。

.. code-block:: c

    #include "esp_private/esp_sys_event_app_init.h"

    ESP_PRE_SCHEDULER_HANDLER_REGISTER(port_start_app_hook, 999)
    {
        // 特定于端口的启动行为
        return ESP_OK;
    }

睡眠
----

睡眠及低功耗相关代码（``esp_sleep.h``、Light-sleep 和 Deep-sleep、睡眠保留等）已从 ``esp_hw_support`` 组件移至新的 ``esp_sleep`` 组件。API 保持不变，且 ``esp_hw_support`` 已将 ``esp_sleep`` 列为公共依赖项，因此现有项目无需修改。使用睡眠 API 的新组件应将 ``esp_sleep`` 添加到 ``REQUIRES`` 或 ``PRIV_REQUIRES`` 中。

睡眠相关的 Kconfig 选项（``CONFIG_ESP_SLEEP_*``）名称保持不变，但其菜单已从 *Component config* > *Hardware Settings* > *Sleep Config* 移至 *Component config* > *Sleep Config*。

OTA 更新
--------

默认启用应用程序回滚
^^^^^^^^^^^^^^^^^^^^

:ref:`app_rollback` 现在默认启用，并使用自动确认模式 (:ref:`CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_ON_STARTUP <CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_ON_STARTUP>`)。此前，回滚功能 (``CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE``) 默认是禁用的，需要应用程序自行调用 :cpp:func:`esp_ota_mark_app_valid_cancel_rollback`。

新的默认设置适用于新建项目，以及配置来自 ``sdkconfig.defaults`` 的项目。对于使用固定的、已提交版本控制的 ``sdkconfig`` 文件的项目，新默认设置同样适用，除非该文件中已经记录了明确的回滚配置：

- 若已设置 ``CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y``，该配置会自动迁移为 :ref:`CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP <CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP>`，此前的应用程序控制确认行为保持不变。
- 若项目此前将回滚保留为默认值（禁用），由于不存在可迁移的旧配置项，该项目会采用新的默认设置，与新建项目一样启用自动确认的回滚功能。

如需保持应用程序回滚为禁用状态，请在 *Bootloader config* > *Application Rollback* > *Enable application rollback* 中显式禁用 :ref:`CONFIG_BOOTLOADER_APP_ROLLBACK`。

对已部署引导加载程序设备的影响
""""""""""""""""""""""""""""""

应用程序回滚功能由第二阶段引导加载程序和应用程序共同实现。如果设备已部署的引导加载程序本身并未支持回滚功能，仅在应用程序中启用回滚是不够的。

在此类设备上，更新为已启用回滚功能的应用程序并不能恢复该安全机制：引导加载程序不会将 OTA 状态从 ``ESP_OTA_IMG_NEW`` 转换为 ``ESP_OTA_IMG_PENDING_VERIFY``，因此更新后首次启动时发生的崩溃不会被检测到，设备也不会回滚至此前正常运行的应用程序。应用程序会在启动时检测到这种情况，并将自身标记为有效，以保持 OTA 状态的一致性，但这本身并不能提供回滚保护。

要为已部署到现场的设备提供该安全机制，必须重新构建支持回滚功能的引导加载程序并将其重新烧录到设备中。

代码大小影响
""""""""""""

与此前的默认配置（禁用回滚）相比，默认启用自动确认的应用程序回滚功能会略微增加代码大小。在 ESP32 上测试 :example:`system/ota/native_ota_example` 示例，引导加载程序大约增加 80 字节，应用程序大约增加 350 字节。具体数值因目标芯片和应用配置而异。

SPIRAM DMA 预留池
-----------------

启用 ``CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`` 时，预留池的能力优先级调整为：

- **调整前**：中优先级 ``MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL``；低优先级 ``MALLOC_CAP_DEFAULT``。
- **调整后**：中优先级 ``MALLOC_CAP_DMA``；低优先级 ``MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL``。

因此 ``heap_caps_malloc(MALLOC_CAP_INTERNAL)`` 不再优先从预留池分配；显式 ``MALLOC_CAP_DMA`` 请求仍会优先使用预留池。

当 ``CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`` 为非 0 值时，``malloc()`` 优先尝试内部内存的那一轮现在会跳过仅以低优先级提供 ``MALLOC_CAP_DEFAULT`` 的堆（预留池，以及部分芯片上的 RTC RAM 和 SPM）。这些堆仅在 PSRAM 耗尽后才会被使用。

``extram_bss`` 链接器片段方案
------------------------------

``extram_bss`` 方案改由 ``esp_system`` 提供，不再依赖 Wi-Fi 组件的链接器片段。

如果工程或组件曾自行定义 ``[scheme:extram_bss]`` 来弥补该方案缺失的问题，升级时请删除自定义的片段定义，保留现有映射。否则，``ldgen`` 会因重复定义而报错。

如需保留自定义的放置规则，请为自定义方案改名，并更新相应的映射。

软件重启
--------

如果某个关闭处理函数，或多个关闭处理函数合计，阻塞时间超过 :ref:`CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS <CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS>` （默认 30 秒），RTC 看门狗会复位芯片，复位原因为 ``ESP_RST_WDT``。将其设为 0 可保持原有行为：处理函数若永不返回，芯片一直不会复位。

及时返回的处理函数不受影响：RTC 看门狗会在最终复位前重新配置为 1 秒，复位原因仍为 ``ESP_RST_SW``。

若启用了 :ref:`CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE <CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE>`，应用程序已经拥有 RTC 看门狗。关闭超时会在关闭窗口内替换该配置。持续喂狗的任务仍可能阻止这次复位。
