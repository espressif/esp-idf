This section applies to :doc:`Build System v2 </api-guides/build-system-v2/index>` only.

``ulp_add_project`` builds the ULP project with the application's configuration. ``ulp_subproject_add`` adds the ULP project as a :doc:`subproject </api-guides/build-system-v2/subprojects>` with a configuration of its own. ``ulp_subproject_add`` takes the options of ``ulp_add_project``. It also takes ``SHARED_CONFIG``, ``SDKCONFIG`` and ``CONFIG_OPTIONS``.

.. code-block:: cmake

    ulp_subproject_add("ULP_APP_NAME" "${CMAKE_SOURCE_DIR}/PATH_TO_DIR_WITH_ULP_PROJECT_FILE/")

A ULP project with a configuration of its own is an ESP-IDF project, built from components. Its ``CMakeLists.txt`` includes ``ulp_project``. Build and configure the ULP project from the application's directory.

.. code-block:: cmake

    cmake_minimum_required(VERSION 3.22)

    include(ulp_project)

    project(${IDF_DEFAULT_PROJECT_NAME} C CXX ASM)

    ulp_project_default()

The sources of such a ULP project are in its ``main`` component, and a library it links is a component in its ``components`` directory. The :example:`lp_core_own_config example <system/ulp/lp_core/lp_core_own_config>` builds a ULP program this way.

Its configuration is stored in an ``sdkconfig`` in the ULP project's directory. ``idf.py ULP_APP_NAME-menuconfig``, run in the application's directory, opens it. To keep the values set in the configuration, commit an ``sdkconfig.defaults`` in the ULP project's directory. ``idf.py ULP_APP_NAME-save-defconfig`` writes it. ``SDKCONFIG`` gives another path for the ``sdkconfig``. A relative path is relative to the ULP project's directory.

.. code-block:: cmake

    ulp_subproject_add("ULP_APP_NAME" "${CMAKE_SOURCE_DIR}/PATH_TO_DIR_WITH_ULP_PROJECT_FILE/"
                       SDKCONFIG sdkconfig.ulp)

Two ULP programs built from the same ULP project directory use the same ``sdkconfig``, unless each is given its own path with ``SDKCONFIG``.

For a ULP project in a component that several applications use, such as a managed component, give ``SDKCONFIG`` an absolute path in the application's directory, for example ``${CMAKE_SOURCE_DIR}/sdkconfig.ulp``. The default path is in the ULP project's directory, which these applications share.

A component of the ULP project can have a ``Kconfig`` file like any component, and its config options are set in the ULP project's configuration. The config options that the ULP program shares with the application are set in the application's configuration, and the ULP project imports their values from it. Among these config options are ``CONFIG_ULP_COPROC_RESERVE_MEM`` and the config options that describe the ULP program, such as ``CONFIG_ULP_ROM_PRINT_ENABLE`` for an LP core program and ``CONFIG_ULP_RISCV_INTERRUPT_ENABLE`` for a ULP RISC-V program. Change these config options in the application's configuration. A value set for one of these config options in the ULP project's configuration is replaced by the application's value on the next build. If the ULP project resolves an imported config option to another value than the application, the build stops with an error that gives both values. The application's ``project_description.json`` lists every imported config option under ``subprojects``. See :doc:`/api-guides/build-system-v2/subprojects`.

If the ULP program uses config options that the application's own components declare, list them with ``CONFIG_OPTIONS``. The ULP project imports them too, so the ULP program uses them under the same names and with the same values as the application. A component of the ULP project must declare them too, for example a component that the ULP project adds with ``EXTRA_COMPONENT_DIRS``.

.. code-block:: cmake

    ulp_subproject_add("ULP_APP_NAME" "${CMAKE_SOURCE_DIR}/PATH_TO_DIR_WITH_ULP_PROJECT_FILE/"
                       CONFIG_OPTIONS CONFIG_EXAMPLE_THRESHOLD CONFIG_EXAMPLE_LABEL)

How a config option is imported is described in :ref:`subproject-main-project-config`.

With ``SHARED_CONFIG``, ``ulp_subproject_add`` builds the ULP project with the application's configuration, as ``ulp_add_project`` does. A config option that only a component of the ULP project declares then gets its default value. ``SDKCONFIG`` and ``CONFIG_OPTIONS`` apply to a ULP project with a configuration of its own only.

.. code-block:: cmake

    ulp_subproject_add("ULP_APP_NAME" "${CMAKE_SOURCE_DIR}/PATH_TO_DIR_WITH_ULP_PROJECT_FILE/" SHARED_CONFIG)

A ULP project that includes ``IDFULPProject``, as shown above, uses the application's configuration. Add it with ``ulp_add_project``, or with ``ulp_subproject_add`` and ``SHARED_CONFIG``.

``ulp_embed_binary`` uses the application's configuration.
