Wear Levelling API
==================

:link_to_translation:`zh_CN:[中文]`

Overview
--------

Most of flash memory and especially SPI flash that is used in {IDF_TARGET_NAME} has a sector-based organization and also has a limited number of erase/modification cycles per memory sector. The wear levelling component helps to distribute wear and tear among sectors more evenly without requiring any attention from the user.

The wear levelling component provides API functions related to reading, writing, erasing, and memory mapping of data in external SPI flash through the partition component. The component also has higher-level API functions which work with the FAT filesystem defined in :doc:`FAT filesystem </api-reference/storage/fatfs>`.

The wear levelling component, together with the FAT FS component, uses FAT FS sectors of 4096 bytes, which is a standard size for flash memory. With this size, the component shows the best performance but needs additional memory in RAM.

To save internal memory, the component has two additional modes which both use sectors of 512 bytes:

- **Performance mode.** Erase sector operation data is stored in RAM, the sector is erased, and then data is copied back to flash memory. However, if a device is powered off for any reason, all 4096 bytes of data is lost.
- **Safety mode.** The data is first saved to flash memory, and after the sector is erased, the data is saved back. If a device is powered off, the data can be recovered as soon as the device boots up.

The default settings are as follows:

- Sector size is 512 bytes
- Performance mode

You can change the settings through the configuration menu.

The wear levelling component does not cache data in RAM. The write and erase functions modify flash directly, and flash contents are consistent when the function returns.


Wear Levelling access API functions
-----------------------------------

This is the set of API functions for working with data in flash:

- ``wl_mount`` - initializes the wear levelling module and mounts the specified partition, formatting it if it does not already contain a valid instance
- ``wl_mount_no_format`` - like ``wl_mount``, but never writes; mounts only an already-valid instance, or returns ``ESP_ERR_NOT_FOUND`` and leaves flash untouched
- ``wl_probe`` - checks whether a partition holds a valid instance without writing to flash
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
