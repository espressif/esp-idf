System
======

:link_to_translation:`en:[English]`

Time
----

* ``{IDF_TARGET_NAME}/rtc.h`` is deprecated, include the replacement ``esp_rtc_time.h`` instead.

Log
---

**Log V2** is introduced in this ESP-IDF version as an enhanced and optional logging implementation. It is fully compatible with **Log V1**, allowing projects to continue using **Log V1** without changes. Developers can enable **Log V2** via the Kconfig option :ref:`CONFIG_LOG_VERSION`. In future ESP-IDF versions, **Log V2** may become the default.

**Key Points**

- Centralized log handling, dynamic formatting, and greater flexibility.
- Slightly higher stack and IRAM usage, with a reduced binary size (refer to measurements in the `Logging Library <../../../api-reference/system/log.rst>`_ document).
- **Log V2**-specific features (e.g., dynamic formatting, detecting the execution context) are not backward-compatible with **Log V1**.

If you use the ``esp_log_write`` (or ``esp_log_writev``) function, replace it with ``esp_log`` (or ``esp_log_va``) to reduce one nested call.

The log handler (``esp_log``) supports internal formatting, so there is no need to construct formatting manually. The code below can be simplified by using ``ESP_LOG_LEVEL_LOCAL``.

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

Pre-Encrypted OTA
-----------------

The ``pre_encrypted_ota`` example has been moved to the `idf-extra-components <https://github.com/espressif/idf-extra-components/tree/master/esp_encrypted_img/examples/pre_encrypted_ota>`__ repository.

.. only:: SOC_SPIRAM_SUPPORTED

    SPIRAM DMA Reserve Pool
    -----------------------

    When :ref:`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` is enabled, the capability priorities of the reserved internal DMA pool have changed:

    - **Before**: medium priority for ``MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL``; low priority for ``MALLOC_CAP_DEFAULT``.
    - **After**: medium priority for ``MALLOC_CAP_DMA`` only; low priority for ``MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL``.

    Allocations that request ``MALLOC_CAP_INTERNAL`` without ``MALLOC_CAP_DMA``, such as FreeRTOS task stacks and TCBs, no longer prefer the reserve pool and use it only after other internal heaps are exhausted. Explicit ``MALLOC_CAP_DMA`` requests still prefer the pool.

    With a non-zero :ref:`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`, the internal-first attempt of ``malloc()`` now skips heaps that provide ``MALLOC_CAP_DEFAULT`` only at low priority: the reserve pool, and on some targets RTC RAM and SPM (for example, SPM and RTC RAM on ESP32-P4). Small ``malloc()`` allocations that previously landed in these heaps are now placed in PSRAM first; these heaps are used only after PSRAM is exhausted. Buffers that must stay in internal memory should be allocated with ``heap_caps_malloc()`` and ``MALLOC_CAP_INTERNAL``.

External BSS linker scheme
--------------------------

``esp_system`` now provides ``extram_bss`` without relying on the Wi-Fi linker fragment.

If you added ``[scheme:extram_bss]`` to your project or component as a workaround, remove that definition. Keep the mappings that use it. ``ldgen`` stops the build if it finds two definitions with the same name.

If your scheme uses different placement rules, give it a new name and update its mappings.
