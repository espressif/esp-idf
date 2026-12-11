Storage
=======

:link_to_translation:`zh_CN:[中文]`

FATFS
-----

Direct FatFs API: Caller-Managed Buffers
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Use the VFS FatFs APIs (``esp_vfs_fat_*``) whenever possible. They manage these buffers automatically.

If your application calls FatFs APIs directly, update your ``FATFS`` and ``FIL`` setup:

- With :ref:`CONFIG_FATFS_USE_DYN_BUFFERS <CONFIG_FATFS_USE_DYN_BUFFERS>` enabled (default), FatFs no longer allocates or frees ``FATFS.win`` or ``FIL.buf``. Passing ``NULL`` now fails with ``FR_NOT_ENOUGH_CORE``. Provide caller-managed buffers of at least the volume sector size (up to ``FF_MAX_SS``) in ``fs.win`` and ``file.buf`` (when ``!FF_FS_TINY``) and free them after unmounting or closing, or disable :ref:`CONFIG_FATFS_USE_DYN_BUFFERS <CONFIG_FATFS_USE_DYN_BUFFERS>` to use static buffers.
- With :ref:`CONFIG_FATFS_LFN_HEAP <CONFIG_FATFS_LFN_HEAP>` enabled (default), ``FATFS`` adds an ``lfnwork`` pointer. Zero-initialize ``FATFS`` (``FATFS fs = {0};``) to keep per-call heap allocation, or assign a ``FF_LFN_WORK_SIZE``-byte buffer to ``fs.lfnwork``.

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
