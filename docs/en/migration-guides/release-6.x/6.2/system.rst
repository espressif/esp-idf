System
======

:link_to_translation:`zh_CN:[中文]`

Reset Reasons
-------------

``soc/reset_reasons.h`` now exposes ``soc_reset_level_t`` and ``soc_reset_get_level()`` to classify a ``soc_reset_reason_t`` as CPU / Core / System / Chip.

Power-glitch reset codes that the TRM classifies as System Reset were renamed to ``RESET_REASON_SYS_PWR_GLITCH``, except ESP32-H4's second code ``0x19``, which is named ``RESET_REASON_SYS_RTC_PWR_GLITCH``. The previous names remain as deprecated macros.

On ESP32-C61, reset code ``0x19`` now reports ``ESP_RST_PWR_GLITCH`` instead of ``ESP_RST_BROWNOUT``; update comparisons against ``ESP_RST_BROWNOUT``.

With :ref:`CONFIG_ESP_PHY_REDUCE_TX_POWER <CONFIG_ESP_PHY_REDUCE_TX_POWER>` enabled, PHY TX power is now also reduced after power-glitch resets on ESP32-C5 and ESP32-S31. Disable the option to keep the previous TX power.

FreeRTOS
---------

The legacy ``port_start_app_hook`` is deprecated and will be removed in ESP-IDF v7.0. To preserve the previous execution order, replace it with an ``ESP_PRE_SCHEDULER_HANDLER_REGISTER`` handler at priority ``999``.

.. code-block:: c

    #include "esp_private/esp_sys_event_app_init.h"

    ESP_PRE_SCHEDULER_HANDLER_REGISTER(port_start_app_hook, 999)
    {
        // Port-specific startup behavior
        return ESP_OK;
    }

Sleep
-----

The sleep and low-power code (``esp_sleep.h``, light and deep sleep, sleep retention, etc.) has been moved out of the ``esp_hw_support`` component into a new ``esp_sleep`` component. The APIs are unchanged, and ``esp_hw_support`` lists ``esp_sleep`` as a public dependency, so existing projects do not need to be updated. New components using sleep APIs should add ``esp_sleep`` to their ``REQUIRES`` or ``PRIV_REQUIRES``.

The sleep Kconfig options (``CONFIG_ESP_SLEEP_*``) keep their names, but the menu moved from *Component config* > *Hardware Settings* > *Sleep Config* to *Component config* > *Sleep Config*.

OTA Updates
-----------

Application Rollback Enabled by Default
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

:ref:`app_rollback` is now enabled by default, using automatic confirmation (:ref:`CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_ON_STARTUP <CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_ON_STARTUP>`). Previously, rollback (``CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE``) was disabled by default and required the application to call :cpp:func:`esp_ota_mark_app_valid_cancel_rollback` itself.

The new default applies to new projects and to any project whose configuration is derived from ``sdkconfig.defaults``. It also applies to projects with a fixed, checked-in ``sdkconfig`` file, unless that file already recorded an explicit rollback setting:

- ``CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`` is automatically migrated to :ref:`CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP <CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP>`, keeping the previous explicit-confirmation behavior unchanged.
- A project that left rollback at its previous default (disabled) has no deprecated option to migrate from, so it picks up the new default and gets rollback with automatic confirmation, the same as a new project.

Projects that must keep application rollback disabled need to explicitly disable :ref:`CONFIG_BOOTLOADER_APP_ROLLBACK` (*Bootloader config* > *Application Rollback* > *Enable application rollback*).

Impact on Devices with an Existing Bootloader
"""""""""""""""""""""""""""""""""""""""""""""

Application rollback is implemented jointly by the second stage bootloader and the application. Enabling it in the application is not sufficient on devices where the bootloader was already deployed without rollback support.

On such devices, updating to an application built with rollback enabled does not restore the safety net: the bootloader never transitions the OTA state from ``ESP_OTA_IMG_NEW`` to ``ESP_OTA_IMG_PENDING_VERIFY``, so a crash on the first boot after the update is not detected, and the device does not roll back to the previous working application. The application detects this situation at startup and marks the application valid to keep the OTA state consistent, but this does not provide rollback protection by itself.

To get the safety net on devices already in the field, the bootloader itself must be rebuilt with rollback support and reflashed.

Code Size Impact
"""""""""""""""""

Enabling application rollback with automatic confirmation by default adds a small amount of code compared to the previous default (rollback disabled). Measured on :example:`system/ota/native_ota_example` for ESP32, the bootloader grows by approximately 80 bytes, and the application by approximately 350 bytes. The exact numbers depend on the target and application configuration.

SPIRAM DMA Reserve Pool
-----------------------

When ``CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`` is enabled, the reserved pool's capability priorities changed:

- **Before**: medium priority for ``MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL``; low priority for ``MALLOC_CAP_DEFAULT``.
- **After**: medium priority for ``MALLOC_CAP_DMA`` only; low priority for ``MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL``.

``heap_caps_malloc(MALLOC_CAP_INTERNAL)`` no longer preferentially uses the reserve pool. Explicit ``MALLOC_CAP_DMA`` requests still do.

With a non-zero ``CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL``, the internal-first attempt of ``malloc()`` now skips heaps that provide ``MALLOC_CAP_DEFAULT`` only at low priority (the reserve pool, and on some targets RTC RAM and SPM). These heaps are used only after PSRAM is exhausted.

External BSS linker scheme
--------------------------

``esp_system`` now provides ``extram_bss`` even in builds without Wi-Fi. If you added ``[scheme:extram_bss]`` to your project or component as a workaround, remove that definition. Keep the mappings that use it. ``ldgen`` stops the build if it finds two definitions with the same name.

If your scheme uses different placement rules, give it a new name and update its mappings.

Software Restart
----------------

If a shutdown handler, or multiple shutdown handlers collectively, block longer than :ref:`CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS <CONFIG_ESP_SYSTEM_SHUTDOWN_HANDLER_TIMEOUT_MS>` (30 seconds by default), the RTC watchdog resets the chip and the reset reason is ``ESP_RST_WDT``. Set it to 0 to keep the previous behavior, where a handler that never returns never resets the chip.

Handlers that finish in time are unchanged: the RTC watchdog is re-armed to 1 second for the final reset, and the reset reason stays ``ESP_RST_SW``.

If :ref:`CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE <CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE>` is enabled, the application already owns the RTC watchdog. The shutdown timeout replaces that configuration for the shutdown window. A task that keeps feeding the RTC watchdog can still prevent the reset.
