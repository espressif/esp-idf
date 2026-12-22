Security
========

:link_to_translation:`zh_CN:[中文]`

Memory Protection
-----------------

Starting from **ESP-IDF v6.2**, on ESP32-C5, ESP32-C6, ESP32-C61, ESP32-H2, and ESP32-P4 the second stage bootloader no longer configures or locks any RISC-V PMP entries. The complete PMP configuration is now programmed and locked by the application during early startup.

A PMP entry locked by the bootloader cannot be reconfigured until the next CPU reset. Since the bootloader on a deployed device is generally never updated, entries locked by an older bootloader could conflict with the PMP layout expected by an application built with a newer ESP-IDF version, leading to boot failures or to memory protection being silently inactive.

Applications built with ESP-IDF are not affected, as they program and lock the full PMP configuration themselves during startup, before any application code runs.

Custom (non-ESP-IDF) applications launched by the ESP-IDF second stage bootloader must not assume that any PMP entries are pre-configured or locked at handoff. Previously, the bootloader configured and locked entries covering, e.g., the ROM and the peripheral address spaces; such applications must now program their own PMP configuration.


Image verification split out of ``bootloader_support``
------------------------------------------------------

Image verification and secure-boot signature checking moved from
``bootloader_support`` into the new ``esp_image_verify`` component. ``bootloader_support`` no longer depends on ``mbedtls``.

- Components that relied on ``bootloader_support`` transitively providing ``mbedtls`` or ``app_update`` must now declare those dependencies explicitly in their ``PRIV_REQUIRES`` / ``REQUIRES``.
- :cpp:func:`bootloader_common_get_sha256_of_partition` is deprecated. Use :cpp:func:`esp_partition_get_sha256` instead.
- In builds that do not include the ``esp_image_verify`` component (no OTA or signed-image features), calling :cpp:func:`esp_partition_get_sha256` or the deprecated function above fails at link time with an undefined reference to ``esp_image_get_metadata`` / ``bootloader_sha256_flash_contents``. Add ``esp_image_verify`` (or ``app_update``, which includes it and provides the OTA APIs) to the calling component's ``PRIV_REQUIRES`` or to the project's ``COMPONENTS`` list.
- Builds enabling :ref:`CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT` must include the ``esp_image_verify`` component, which provides the startup check that verifies the running app's signature.
  Apps using OTA get it automatically through ``app_update``; apps that trim the component graph (e.g. ``MINIMAL_BUILD``) must add ``esp_image_verify`` (or ``app_update``) to a ``PRIV_REQUIRES`` list or the project ``COMPONENTS``. Such builds fail with a ``#error`` instead of silently skipping the configured check.
- The Kconfig option ``CONFIG_SECURE_SIGNED_DATA_PARTITION`` was renamed to ``CONFIG_APP_UPDATE_SECURE_SIGNED_DATA_PARTITION`` (old name still accepted via ``sdkconfig.rename``).


Build error for constant ``ESP_FAULT_ASSERT()`` conditions
----------------------------------------------------------

``ESP_FAULT_ASSERT()`` now evaluates its condition in a separate function, so each of its three checks reads the condition's inputs from memory. Previously, when the condition was a value that a preceding check had already tested, GCC compiled the three checks as tests of a constant, and a fault that skipped the preceding check was not detected.

The separate function is placed with the object file that contains the assert, and does not inherit ``IRAM_ATTR`` from the function that contains it. For code that runs while the flash cache is disabled, place the whole object file in IRAM with a linker fragment (``noflash``). Do not use ``ESP_FAULT_ASSERT()`` in a function that is placed in IRAM on its own, with ``IRAM_ATTR`` or with a linker fragment entry for that function, in an object file that is otherwise placed in flash. C code built with Clang has no nested functions, so it keeps the previous inline evaluation and the problem described above.

With GCC and optimization enabled, the build now fails with ``ESP_FAULT_ASSERT(): CONDITION is known at compile time here`` when the condition is constant without depending on any variable of the calling function, for example ``ESP_FAULT_ASSERT(1)`` or a check of a feature that is disabled in the current configuration. Such a check cannot detect a fault. Build the assert only when its condition is computed at run time, for example under the same ``#if`` as the feature it checks.

The build check does not find every assert that tests a proven value. If the preceding check fully determines a variable, for example a ``bool`` built with ``&&``, the compiler can store the proven value for the assert to read. Write the check itself in the assert, for example ``ESP_FAULT_ASSERT(a && b)``. See :component_file:`esp_common/include/esp_fault.h`.
