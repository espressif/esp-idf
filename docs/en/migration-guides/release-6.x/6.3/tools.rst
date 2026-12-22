Tools
=====

:link_to_translation:`zh_CN:[中文]`

``idf.py create-project`` Creates a Build System v2 Project
-----------------------------------------------------------

``idf.py create-project`` now creates a project that uses the :doc:`CMake-based build system v2 </api-guides/build-system-v2/index>`. In previous versions, the created project used build system v1. Existing projects are not affected.

In build system v1, a ``main`` component that declares no dependencies requires all other components in the build. Build system v2 does not have this rule. The ``main`` component of the created project declares no dependencies. To include a header file from another component, add that component to ``REQUIRES`` or ``PRIV_REQUIRES`` in ``main/CMakeLists.txt``.

For example, the ``driver/gpio.h`` header file belongs to the ``esp_driver_gpio`` component:

.. code-block:: cmake
    :caption: main/CMakeLists.txt

    idf_component_register(SRCS "my_project.c"
                           PRIV_REQUIRES esp_driver_gpio
                           INCLUDE_DIRS ".")

Without ``PRIV_REQUIRES esp_driver_gpio``, the build fails with ``fatal error: driver/gpio.h: No such file or directory``. ``idf.py`` then prints a hint with the name of the component that provides the header file.

As in build system v1, the :ref:`common components <cmakev2-term-common-components>` and the dependencies from ``main/idf_component.yml`` are added automatically.
