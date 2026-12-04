.. This file gets included from auto-generated part of idf-tools.rst.
.. Comments "tool-NAME-notes" act as delimiters.
.. This zh_CN version is a duplicate of en version, since includes are not expanded recursively
.. before processing :start-after: and :end-before: options.


.. tool-xtensa-esp-elf-gdb-notes


---

.. tool-riscv32-esp-elf-gdb-notes


---

.. tool-xtensa-esp-elf-notes


---

.. tool-riscv32-esp-elf-notes


---

.. tool-esp32ulp-elf-notes


---

.. tool-openocd-esp32-notes


---

.. tool-cmake-notes

On Linux and macOS, it is recommended to install CMake using the OS-specific package manager (like apt, yum, brew, etc.). However, for convenience it is possible to install CMake using idf_tools.py along with the other tools.

---

.. tool-esp-clang-notes


---

.. tool-esp-clang-libs-notes

---

.. tool-esp-clangd-notes

---

.. tool-esp-lld-notes

---

.. tool-ninja-notes

On Linux and macOS, it is recommended to install ninja using the OS-specific package manager (like apt, yum, brew, etc.). However, for convenience it is possible to install ninja using idf_tools.py along with the other tools.

---

.. tool-idf-exe-notes


---

.. tool-ccache-notes


---

.. tool-dfu-util-notes


---

.. tool-esp-rom-elfs-notes


---

.. tool-qemu-xtensa-notes

Some ESP-specific instructions for running QEMU for Xtensa chips are here: https://github.com/espressif/esp-toolchain-docs/blob/main/qemu/esp32/README.md

---

.. tool-qemu-riscv32-notes

Some ESP-specific instructions for running QEMU for RISC-V chips are here: https://github.com/espressif/esp-toolchain-docs/blob/main/qemu/esp32c3/README.md

---

.. tool-esp-emu-notes

esp-emu 是一个独立的二进制文件，无需额外的系统库。预构建的二进制文件适用于 Linux x86_64 / arm64 和 macOS Apple Silicon。如果你使用 ESP-IDF 安装管理器（EIM）管理 ESP-IDF，请使用 ``eim fix -p <path-to-esp-idf-installation> --idf-tools esp-emu`` 安装或更新 esp-emu，该命令会安装 ESP-IDF 所固定的版本。

---

.. tool-esp-idf-configdep-notes


---

.. tool-idf-python-notes


---

.. tool-idf-python-wheels-notes


---
