ESP 模拟器 (esp-emu)
====================

:link_to_translation:`en:[English]`

乐鑫维护 `esp-emu <https://github.com/espressif/esp-emulator>`_，这是一个支持 {IDF_TARGET_NAME} 的模拟器。它通过模拟 {IDF_TARGET_NAME} 的 CPU、内存和多个外设，使应用程序无需真实硬件即可运行。

:doc:`idf.py <idf-py>` 支持在该模拟器中运行和调试应用程序，因此不必将应用程序烧录到开发板，也可以便捷地进行测试。

先决条件
--------

要使用 ``idf.py`` 和该模拟器，首先需要安装 ``esp-emu`` 工具。ESP-IDF 为 x86_64 和 arm64 版本的 Linux，以及 arm64 版本的 macOS 提供了预构建的二进制文件。

推荐的安装程序是 ESP-IDF 安装管理器 (EIM)，即用于配置 ESP-IDF 的安装程序。在全新安装过程中，请在工具选择步骤中选择 ``esp-emu``。

如需将该工具添加到已有的安装中，请运行以下命令：

.. code-block:: console

    eim fix -p <path-to-esp-idf-installation> --idf-tools esp-emu

安装完成后，请在 ESP-IDF 目录中运行 ``. ./export.sh``，从而将该二进制文件添加到 ``PATH`` 中。

预构建的二进制文件无需额外的系统库。

如需使用自定义位置的二进制文件，请将 ``ESP_EMU_PATH`` 环境变量设置为该二进制文件的完整路径。

用法
----

运行应用程序
~~~~~~~~~~~~

请使用以下命令，在模拟器中运行应用程序：

.. code-block:: console

    idf.py esp-emu

该命令会构建应用程序，生成合并后的 flash 镜像，然后启动模拟器。模拟器会运行自己的控制台，并直接在终端中打印固件输出。

要停止模拟器，请按 ``Ctrl-C``。达到指定的 ``--timeout`` 时，或在输出中检测到指定的 ``--exit-on`` 字符串时，模拟器也会退出。

要在指定时长后停止模拟器，请使用 ``--timeout`` 选项：

.. code-block:: console

    idf.py esp-emu --timeout 10s

要使模拟器在输出中出现指定字符串时以状态码 0 退出，请使用 ``--exit-on`` 选项：

.. code-block:: console

    idf.py esp-emu --exit-on 'main_task: Returned from app_main'

调试
~~~~

要在模拟器中调试应用程序，请使用两个终端。

* 在第一个终端中运行：

  .. code-block:: console

    idf.py esp-emu --gdb

  该命令会以在复位向量处暂停的状态启动模拟器，并启动 GDB 服务器。GDB 连接后应用程序才开始执行。模拟器的控制台输出仍显示在该终端中。

* 在第二个终端中运行：

  .. code-block:: console

    idf.py gdb

  该命令会启动交互式 GDB 会话，并将其连接到模拟器。此时你可以像在真实硬件上一样调试应用程序。

传递额外参数
~~~~~~~~~~~~

要将额外参数直接传递给模拟器，请使用 ``--esp-emu-extra-args`` 选项。

例如，要设置模拟器向固件广播的 Wi-Fi SSID，请运行：

.. code-block:: console

    idf.py esp-emu --esp-emu-extra-args "--wifi-ssid esp-test"

有关完整的选项列表，请参阅 `README.md <https://github.com/espressif/esp-emulator/blob/main/README.md>`__。
