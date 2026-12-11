存储
====

:link_to_translation:`en:[English]`

FATFS
-----

直接调用 FatFs API：由调用方管理的缓冲区
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

请尽可能使用 VFS FatFs API（``esp_vfs_fat_*``）。这些接口会自动管理相关缓冲区。

如果应用程序直接调用 FatFs API，请更新 ``FATFS`` 和 ``FIL`` 的初始化方式：

- 启用 :ref:`CONFIG_FATFS_USE_DYN_BUFFERS <CONFIG_FATFS_USE_DYN_BUFFERS>` （默认启用）时，FatFs 不再在内部为 ``FATFS.win`` 或 ``FIL.buf`` 分配或释放内存。传入 ``NULL`` 现在会失败并返回 ``FR_NOT_ENOUGH_CORE``。请为 ``fs.win`` 和 ``file.buf`` （在 ``!FF_FS_TINY`` 时）提供由调用方管理、不小于卷扇区大小（最大为 ``FF_MAX_SS``）的缓冲区，并在卸载或关闭后自行释放；或者禁用 :ref:`CONFIG_FATFS_USE_DYN_BUFFERS <CONFIG_FATFS_USE_DYN_BUFFERS>` 以使用静态缓冲区。
- 启用 :ref:`CONFIG_FATFS_LFN_HEAP <CONFIG_FATFS_LFN_HEAP>` （默认启用）时，``FATFS`` 新增了 ``lfnwork`` 指针。请将 ``FATFS`` 零初始化（例如 ``FATFS fs = {0};``）以保留按次从堆分配的行为，或为 ``fs.lfnwork`` 指定一块大小为 ``FF_LFN_WORK_SIZE`` 字节的缓冲区。

.. code-block:: c

    FATFS fs = {0};
    #if FF_USE_DYN_BUFFER
    static BYTE win[FF_MAX_SS];
    fs.win = win;
    #endif

    FIL file = {0};
    #if !FF_FS_TINY && FF_USE_DYN_BUFFER
    static BYTE file_buf[FF_MAX_SS];
    file.buf = file_buf;
    #endif
