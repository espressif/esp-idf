ESP Emulator (esp-emu)
======================

:link_to_translation:`zh_CN:[中文]`

Espressif maintains `esp-emu <https://github.com/espressif/esp-emulator>`_, an emulator that supports {IDF_TARGET_NAME}. It allows applications to run without physical hardware by emulating the CPU, memory, and several peripherals of {IDF_TARGET_NAME}.

:doc:`idf.py <idf-py>` provides commands to run and debug applications in the emulator. This makes it convenient to test applications before flashing them to a physical board.

Prerequisites
-------------

To use the emulator with ``idf.py``, you must first install the ``esp-emu`` tool. ESP-IDF provides pre-built binaries for Linux (x86_64 and arm64) and macOS (arm64).

The recommended installation method is the ESP-IDF Installation Manager (EIM), which is used to install ESP-IDF. During a new installation, select ``esp-emu`` in the tool selection step.

To add the tool to an existing ESP-IDF installation, run the following command:

.. code-block:: console

    eim fix -p <path-to-esp-idf-installation> --idf-tools esp-emu

After the installation is complete, run ``. ./export.sh`` from the ESP-IDF directory to add the emulator binary to your ``PATH``.

The pre-built binaries do not require any additional system libraries.

To use an emulator binary installed at a custom location, set the ``ESP_EMU_PATH`` environment variable to the full path of the binary.

Usage
-----

Running an Application
~~~~~~~~~~~~~~~~~~~~~~

To build and run an application in the emulator, execute the following command:

.. code-block:: console

    idf.py esp-emu

This command builds the application, generates a merged flash image, and starts the emulator. The emulator runs its own console and displays the firmware output directly in the terminal.

To stop the emulator, press ``Ctrl-C``. The emulator also exits when the specified ``--timeout`` expires or the specified ``--exit-on`` string is detected in the output.

To stop the emulator after a specified duration, use the ``--timeout`` option:

.. code-block:: console

    idf.py esp-emu --timeout 10s

To make the emulator exit with status code 0 when a specified string appears in the output, use the ``--exit-on`` option:

.. code-block:: console

    idf.py esp-emu --exit-on 'main_task: Returned from app_main'

Debugging
~~~~~~~~~

You can debug an application running in the emulator using two terminal windows.

* In the first terminal, start the emulator in GDB mode:

  .. code-block:: console

    idf.py esp-emu --gdb

  This command starts the emulator in a halted state at the reset vector and launches a GDB server. The application starts executing when GDB connects. The emulator console output remains visible in this terminal.

* In the second terminal, start the GDB session:

  .. code-block:: console

    idf.py gdb

  This command launches an interactive GDB session and connects it to the emulator. You can then debug the application in the same way as you would when debugging an application running on physical hardware.

Passing Additional Arguments
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

To pass additional arguments directly to the emulator, use the ``--esp-emu-extra-args`` option.

For example, to set the Wi-Fi SSID that the emulator advertises to the firmware, run:

.. code-block:: console

    idf.py esp-emu --esp-emu-extra-args "--wifi-ssid esp-test"

For a complete list of supported options, refer to the `esp-emu README <https://github.com/espressif/esp-emulator/blob/main/README.md>`__.
