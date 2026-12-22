Wear Levelling API
==================

:link_to_translation:`zh_CN:[中文]`

Overview
--------

Most of flash memory and especially SPI flash that is used in {IDF_TARGET_NAME} has a sector-based organization and also has a limited number of erase/modification cycles per memory sector. The wear levelling component helps to distribute wear and tear among sectors more evenly without requiring any attention from the user.

The wear levelling component provides API functions related to reading, writing, and erasing data in external SPI flash through the partition component. Higher-level API functions that combine wear levelling with the FAT filesystem are provided in :doc:`FAT filesystem </api-reference/storage/fatfs>`.

The wear levelling component, together with the FAT FS component, uses FAT FS sectors of 4096 bytes, which is a standard size for flash memory. With this size, the component shows the best performance but needs additional memory in RAM.

To save internal memory, 512-byte sectors can be used. However, this can introduce reliability issues during power loss. Because mitigating these issues adds performance overhead, two modes are provided: Performance and Safety. See :ref:`512-byte Sector Modes` for more details.

By default, 4096-byte sectors are used. When 512-byte sectors are selected, Safety mode is enabled by default.

You can change the settings through the configuration menu.

The wear levelling layer does not cache user data between calls. For synchronous SPI flash partitions accessed through ``wl_mount()``, a successful ``write`` or ``erase`` means the underlying flash operation has completed. For BDL-backed storage, a successful call does not guarantee persistence if the underlying device buffers writes. In 512-byte Performance mode, neighboring data is held in RAM only while a partial-sector erase runs.


Wear Levelling access API functions
-----------------------------------

The following functions are provided for working with a wear-leveled partition:

- ``wl_mount`` - initializes the wear levelling module and mounts the specified partition
- ``wl_unmount`` - unmounts the partition and deinitializes the wear levelling module
- ``wl_erase_range`` - erases a range of addresses in flash
- ``wl_write`` - writes data to a partition
- ``wl_read`` - reads data from a partition
- ``wl_size`` - returns the size of available memory in bytes
- ``wl_sector_size`` - returns the size of one sector

As a rule, try to avoid using raw wear levelling functions and use filesystem-specific functions instead.

Single instance per medium
--------------------------

A wear-levelling engine keeps mutable state on the medium (position records, spare sector, and similar metadata). **Only one engine may own a given physical medium at a time** — typically one SPI flash partition. ``wl_mount()`` does not detect a second mount of the same partition; overlapping mounts are not supported and can corrupt wear-levelling metadata.

Block Device Layer (BDL) support
--------------------------------

Wear levelling can also sit in a :doc:`Block Device Layer </api-reference/storage/blockdev>` stack through ``wl_get_blockdev()``. That call creates a **standalone** wear-levelling engine on top of a bottom BDL handle (for example an ``esp_partition`` BDL). The returned handle is released with ``dev->ops->release(dev)``, which also destroys that engine. The BDL path does not use ``wl_handle_t`` and is independent of ``wl_mount()`` / ``wl_unmount()``.

The same single-owner rule applies: ``wl_get_blockdev()`` does not consult the legacy ``wl_handle_t`` table, nor detect another live BDL WL instance on the same bottom device. Do not call it twice for the same medium, and do not mix it with ``wl_mount()`` on that medium. Concurrent access through several BDL handles to one shared WL instance is not implemented yet.


Memory Size
-----------

The memory size is calculated in the wear levelling module based on partition parameters. The module uses some sectors of flash for internal data.


.. _512-byte Sector Modes:

512-byte Sector Modes
---------------------

This section assumes a device with 4096-byte physical erase sectors, as on typical SPI flash. For BDL-backed storage, wear levelling uses the underlying device's erase size, so the buffer sizes, flash overhead, and minimum partition sizes below are specific to the 4096-byte case. With this geometry, multiple 512-byte virtual sectors share one physical sector, so a partial erase must preserve the neighboring sectors. With 4096-byte sectors, each logical sector occupies one physical sector and no neighboring data needs to be preserved.

When using 512-byte sectors, you must choose between the two modes:

- **Performance mode**: Fast operation with RAM buffering
- **Safety mode**: Slower operation that preserves neighboring sectors in the same physical sector during a partial-sector erase

Quick Comparison
^^^^^^^^^^^^^^^^

The following table compares all three sector configurations:

.. list-table::
   :header-rows: 1
   :widths: 25 15 20 20 20

   * - Configuration
     - Speed
     - Power Loss Safety
     - RAM Usage (per FS / per file)
     - Min. FAT Partition Size
   * - 4096-byte sectors
     - Fastest
     - ✅ No extra handling needed
     - 4096 / 4096 bytes
     - 32 KB (1 FAT) / 36 KB (2 FATs)
   * - 512-byte Performance mode
     - Fast
     - ❌ Other data in same physical sector at risk
     - 512 / 512 bytes (+4096 WL buffer per FS)
     - 20 KB
   * - 512-byte Safety mode
     - Slower
     - ✅ Other data in same physical sector preserved
     - 512 / 512 bytes (+4096 WL buffer per FS)
     - 28 KB

Configuration
^^^^^^^^^^^^^

Via ``menuconfig``: **Component config → Wear Levelling → Wear Levelling library sector size**

- Select **512** to use 512-byte virtual sectors (reduces per-file RAM usage but requires choosing a sector mode)
- Choose **Sector store mode**: Performance mode or Safety mode (default)

**Minimum FAT partition sizes (with WL overhead):**

- 4096-byte sectors: 32 KB with ``use_one_fat = true`` (16 KB WL overhead + 4 FAT sectors of 4 KB), or 36 KB with the default two FATs (raw WL without FAT needs 20 KB)
- 512-byte Performance mode: 20 KB (16 KB WL overhead + one 4 KB WL page, i.e. 8 FAT sectors)
- 512-byte Safety mode: 28 KB (16 KB WL overhead + 8 KB safety sectors + one 4 KB WL page)

Performance Mode
^^^^^^^^^^^^^^^^

**How it works:** When erasing a 512-byte virtual sector, other data that shares the same 4096-byte physical sector is stored in RAM, the entire physical sector is erased, then data is written back.

**Risks:**

- **Data loss** - if power is lost after the physical sector erase starts and before the write-back finishes, the other 512-byte sectors in that 4096-byte physical sector (up to 3.5 KB) are lost
- **Filesystem corruption** - if the lost sectors hold filesystem metadata, the filesystem may become unmountable

**When to use:** Stable power supply, partition can be reformatted if needed, performance is critical.

Safety Mode
^^^^^^^^^^^

**How it works:** When an erase covers only part of a physical sector, Safety mode first saves the other data that shares the same physical sector to a backup area in flash, marks the operation as "in progress", then performs the erase and restores the data. If power is lost, the operation is completed automatically on the next mount. Erases that cover whole physical sectors need no backup and have no extra cost.

**What it protects:** Other data that shares the same physical flash sector, during a partial-sector erase. It does not make filesystem updates atomic, so the filesystem can still become unmountable after a power loss (see :ref:`Power Loss Scenarios <wl-power-loss-scenarios>`).

**What it does NOT protect:** The data being erased is still erased as intended - only other data in the same physical sector is preserved.

The Two Extra Sectors (8 KB overhead)
"""""""""""""""""""""""""""""""""""""

Safety mode requires 2 additional 4096-byte sectors. They are taken from the end of the wear-levelled area, so they are wear-levelled like user data:

1. **Dump Sector**: Stores backup of data to preserve during erase
2. **Transaction State Sector**: Tracks whether a recovery operation is needed and which sector is being modified

Recovery Mechanism
""""""""""""""""""

**Normal operation:**

1. Write preserved data to dump sector
2. Write transaction state (``sector_restore_sign = WL_EXT_SAFE_OK``)
3. Erase target sector and restore data
4. Clear transaction state

**After power loss:** On the next mount, if ``sector_restore_sign == WL_EXT_SAFE_OK``, the recovery reads the backup from the dump sector, erases the target sector, and **restores data** that was not part of the erase operation. The erase itself completes normally.

Power Loss Timing
"""""""""""""""""

The order of operations in Safety mode determines which failures are tolerable:

- **Before transaction state is written** (power loss during dump sector write): The target sector is never erased; original data remains intact. The incomplete dump sector contents are ignored on mount (no marker is set) and overwritten by the next partial-sector erase. No recovery is needed.
- **After the transaction record is fully written** (power loss during target erase or restore): Recovery can replay the erase and restore neighboring sectors while the transaction record remains intact. If power fails while the transaction record itself is being written or cleared, the marker may still match even though the record is incomplete. In that case, safe recovery is not guaranteed.

This works because, in normal operation, the dump sector is always written **before** the transaction state is committed, so a power loss during the backup step does not leave the transaction state marker (``WL_EXT_SAFE_OK = 0x12345678``) set with an incomplete backup in the dump sector.

Trade-offs
""""""""""

**Advantages** (for power loss during a partial-sector erase):

- Other data in the same physical sector is not lost
- Automatic recovery on the next mount

**Disadvantages:**

- Slower than Performance mode
- 8 KB additional flash overhead
- Higher flash wear: every erase that covers only part of a physical sector needs 3 extra sector erases (the dump sector once, the transaction state sector twice) and 2 extra writes (the dump backup and the transaction state). With FatFS, this applies to nearly every sector write, because FatFS erases each 512-byte sector before writing it.
- Only protects other data in the same physical sector, not the data being erased

**When to use:** Battery-powered devices, unstable power, remote devices where reflashing is difficult.

Limitations
^^^^^^^^^^^

.. note::
   Safety mode provides protection against power loss during sector erase operations, but it is not a complete fail-safe mechanism. There may be edge cases or other failure scenarios not covered by the protection mechanism. For critical applications, consider additional safeguards such as redundant storage or validation checksums.

1. **Recovery scope**: Only the ``erase_sector_fit()`` operation is protected (erasing virtual 512-byte sectors within a 4096-byte physical sector). Other operations such as writes are not covered by the Safety mode recovery mechanism. WL state updates are protected in all modes by their own mechanism (two state copies with CRC).

.. _wl-power-loss-scenarios:

Power Loss Scenarios
^^^^^^^^^^^^^^^^^^^^

The following table summarizes the impact of power loss during different operations for both 512-byte sector modes:

.. list-table::
   :header-rows: 1
   :widths: 40 30 30

   * - Power Loss During
     - Performance mode
     - Safety mode
   * - Reading data
     - ✅ No issues
     - ✅ No issues
   * - Simple write (no erase)
     - ⚠️ Partial or no data written
     - ⚠️ Partial or no data written
   * - Sector erase operation
     - ❌ **Other data in same physical sector may be lost, filesystem may be corrupted**
     - ✅ **Other data in the same physical sector is protected during a partial-sector erase; filesystem consistency is not guaranteed**

.. note::
   The SPI-flash FatFS driver erases the target range before programming it. If power fails between those steps, the target can remain erased; if it fails during programming, the target can be partially written. Safety mode does not protect the new data being written or make the two steps atomic.

Memory and Flash Usage
^^^^^^^^^^^^^^^^^^^^^^

The following table shows the RAM usage for each sector configuration when used with a FAT filesystem (with the default ``CONFIG_FATFS_PER_FILE_CACHE`` enabled):

.. list-table::
   :header-rows: 1
   :widths: 35 22 22 21

   * - Configuration
     - Per Filesystem
     - Per Opened File
     - WL Buffer
   * - 4096-byte sectors
     - 4096 bytes
     - 4096 bytes
     - Not used
   * - 512-byte modes
     - 512 bytes
     - 512 bytes
     - 4096 bytes (per FS)

.. note::
   While 512-byte sectors reduce per-file and per-filesystem RAM usage, they require a 4096-byte WL sector buffer in RAM for each mounted partition. With no files open (or with ``CONFIG_FATFS_PER_FILE_CACHE`` disabled), 512-byte sectors use 512 bytes more RAM than 4096-byte sectors. Each simultaneously open file then saves 3584 bytes.

**Flash overhead:**

- All modes: WL metadata (2 state sectors and 1 config sector) and 1 dummy sector, i.e. 16 KB for partitions up to 1008 KB. The state sectors grow for larger partitions.
- Safety mode adds: 8 KB (2 sectors for transaction log)

Use ``wl_size()`` to query actual available space after overhead.

Implementation Notes
^^^^^^^^^^^^^^^^^^^^

**Class hierarchy:**

.. code-block:: text

    Flash_Access (storage access interface)
        |
        v
    WL_Flash (wear levelling, 4096-byte sectors)
        |
        v
    WL_Ext_Perf (512-byte Performance mode)
        |
        v
    WL_Ext_Safe (512-byte Safety mode, adds recovery)
