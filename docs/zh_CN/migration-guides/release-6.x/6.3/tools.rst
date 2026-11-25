工具
====

:link_to_translation:`en:[English]`

``idf.py create-project`` 创建构建系统 v2 工程
-------------------------------------------------

``idf.py create-project`` 现在会创建使用 :doc:`基于 CMake 的构建系统 v2 </api-guides/build-system-v2/index>` 的工程。在之前的版本中，创建的工程使用构建系统 v1。现有工程不受影响。

在构建系统 v1 中，未声明任何依赖的 ``main`` 组件会依赖构建中的所有其他组件。构建系统 v2 没有这一规则。创建的工程中，``main`` 组件未声明任何依赖。要包含其他组件的头文件，请在 ``main/CMakeLists.txt`` 中将该组件添加到 ``REQUIRES`` 或 ``PRIV_REQUIRES``。

例如，头文件 ``driver/gpio.h`` 属于 ``esp_driver_gpio`` 组件：

.. code-block:: cmake
    :caption: main/CMakeLists.txt

    idf_component_register(SRCS "my_project.c"
                           PRIV_REQUIRES esp_driver_gpio
                           INCLUDE_DIRS ".")

若没有 ``PRIV_REQUIRES esp_driver_gpio``，构建将失败，并报错 ``fatal error: driver/gpio.h: No such file or directory``。随后，``idf.py`` 会打印一条提示，指出提供该头文件的组件名称。

与构建系统 v1 相同，:ref:`通用组件 <cmakev2-term-common-components>` 以及 ``main/idf_component.yml`` 中的依赖项会自动添加。
