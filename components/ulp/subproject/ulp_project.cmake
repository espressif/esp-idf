# ULP subproject entry point for CMake v2 full-subproject builds.
#
# A ULP child project includes this file instead of tools/cmakev2/idf.cmake
# directly. It pulls in the cmakev2 build system and layers the ULP subproject
# API on top: ulp_project_init, ulp_build_executable, ulp_build_binary and
# ulp_project_default, the ULP analogs of idf_project_init,
# idf_build_executable, idf_build_binary and idf_project_default.

# Only an application built with build system v2 passes __ULP_BUILDV2. Stop
# with the steps to fix the ULP project in any other application.
if(NOT __ULP_BUILDV2)
    message(FATAL_ERROR "This ULP project includes ulp_project, the build system v2 entry point, so the "
                        "application that builds it must use build system v2 too. Build the application "
                        "with build system v2, or write the ULP project's "
                        "CMakeLists.txt with include(IDFULPProject), as 'Using a Custom CMake Project' in "
                        "the LP core and ULP RISC-V documentation shows.")
endif()

# The components a ULP program is built against live inside this subproject, so
# an application build does not discover them. Added before components are
# searched for.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")

include(${IDF_PATH}/tools/cmakev2/idf.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/IDFULPProjectCommon.cmake)

set(NON_OS_BUILD 1)
# Clearing common components below only prevents automatic app-component closure.
# Explicitly included ULP dependencies still read NON_OS_BUILD to select their no-OS shape.
idf_build_set_property(NON_OS_BUILD 1)

# The component a ULP program of the detected architecture is built against.
function(__ulp_arch_component out_var)
    if(BUILD_RISCV)
        set(component ulp_riscv)
    elseif(BUILD_LP_CORE)
        set(component lp_core)
    elseif(BUILD_FSM)
        set(component ulp_fsm)
    else()
        idf_die("Unable to determine the ULP type. Set ULP_TYPE to riscv, lp_core or fsm.")
    endif()

    set(${out_var} "${component}" PARENT_SCOPE)
endfunction()

# Reset the compile/link state inherited from the parent app build and select
# ULP-specific build behavior. Idempotent within a child configure.
function(__ulp_prepare_build)
    idf_build_get_property(ulp_build_prepared __ULP_BUILD_PREPARED)
    if(ulp_build_prepared)
        return()
    endif()

    if(BUILD_FSM)
        check_expected_tool_version("esp32ulp-elf" ${CMAKE_ASM_COMPILER})
        # FSM links with esp32ulp-elf-ld directly, not through GCC, so avoid
        # GCC-driver link grouping flags from the generic executable helper.
        idf_build_set_property(LINKER_TYPE ULP_FSM)
    endif()

    # ULP projects use their own toolchain files and component-provided options,
    # so discard compile/link options added for normal app builds.
    foreach(property IN ITEMS
        COMPILE_OPTIONS
        C_COMPILE_OPTIONS
        CXX_COMPILE_OPTIONS
        ASM_COMPILE_OPTIONS
        COMPILE_DEFINITIONS
        LINK_OPTIONS)
        idf_build_set_property(${property} "")
    endforeach()

    # A ULP program is built against the component for its architecture, so
    # every component of the child gets it without naming it. Nothing else of
    # the application component closure applies, and the interfaces are set
    # here rather than through __init_common_components, which would also add
    # the target's architecture component.
    __ulp_arch_component(ulp_component)

    idf_component_get_property(ulp_component_interface "${ulp_component}" COMPONENT_INTERFACE)
    idf_build_set_property(__COMPONENT_REQUIRES_COMMON "${ulp_component}")
    idf_build_set_property(__COMMON_COMPONENT_INTERFACES "${ulp_component_interface}")
    idf_build_set_property(__COMMON_COMPONENTS_INITIALIZED YES)
    idf_component_include("${ulp_component}")

    idf_build_set_property(__ULP_BUILD_PREPARED YES)
endfunction()

#[[api
.. cmakev2:macro:: ulp_project_init

    .. code-block:: cmake

        ulp_project_init()

    Initialize a ULP full-subproject build. Calls :cmakev2:ref:`idf_project_init`
    and then sets up the build for the ULP type that the application passes in
    ``ULP_TYPE`` and resets the compile and link options inherited from the
    parent application build, so the ULP executable uses only its own toolchain
    and component-provided options.

    This is the ULP analog of :cmakev2:ref:`idf_project_init` and is the entry
    point for projects that build more than one ULP executable, followed by
    :cmakev2:ref:`ulp_build_executable` and :cmakev2:ref:`ulp_build_binary`
    calls. For the common single-executable case use
    :cmakev2:ref:`ulp_project_default` instead.
#]]
macro(ulp_project_init)
    idf_project_init()
    ulp_detect_build_type()
    ulp_apply_build_type_options()
    __ulp_prepare_build()
endmacro()

#[[
    __ulp_create_config_targets(executable)

    Create the configuration targets for a ULP project that has a
    configuration of its own. The <name>-menuconfig target and the other
    configuration targets of the application run them.

    Created for the first executable rather than in ulp_project_init(), because
    the menu is built from what an executable links and none exists yet at that
    point. A ULP project has one configuration however many executables it
    builds.
#]]
function(__ulp_create_config_targets executable)
    if(NOT IDF_SUBPROJECT_OWN_CONFIG OR TARGET menuconfig)
        return()
    endif()

    idf_create_menuconfig("${executable}" TARGET menuconfig)
    idf_create_confserver("${executable}" TARGET confserver)
    idf_create_save_defconfig()
    idf_create_config_report("${executable}" TARGET config-report)
endfunction()

#[[api
.. cmakev2:function:: ulp_build_executable

    .. code-block:: cmake

        ulp_build_executable(<executable>
                             [COMPONENTS <component>...]
                             [MAPFILE_TARGET <target>])

    *executable[in]*

        Name of the ULP executable target to create.

    Build a ULP executable. This is the ULP analog of
    :cmakev2:ref:`idf_build_executable` and forwards its arguments to
    :cmakev2:ref:`idf_build_executable`. Call :cmakev2:ref:`ulp_build_binary`
    for each executable that should produce embeddable ULP artifacts.

    In a ULP project with a configuration of its own, the first call also
    creates the ``menuconfig``, ``confserver``, ``save-defconfig`` and
    ``config-report`` targets.
#]]
function(ulp_build_executable executable)
    if("PREFIX" IN_LIST ARGN)
        message(FATAL_ERROR "Use ulp_build_binary(${executable} PREFIX ...) to set ULP symbol prefixes.")
    endif()

    idf_build_executable(${executable} ${ARGN})

    __ulp_create_config_targets("${executable}")
endfunction()

#[[api
.. cmakev2:function:: ulp_build_binary

    .. code-block:: cmake

        ulp_build_binary(<executable>
                         [PREFIX <prefix>])

    *executable[in]*

        ULP executable target for which to generate embeddable artifacts.

    *PREFIX[in,opt]*

        Symbol name prefix for the generated symbol header and linker export
        files. Defaults to ``ulp_``. Use a distinct prefix per executable when a
        project builds several ULP binaries.

    Generate the ``.bin`` payload and symbol header/linker export files for a
    ULP executable. This is the ULP analog of :cmakev2:ref:`idf_build_binary`.
#]]
function(ulp_build_binary executable)
    cmake_parse_arguments(_ULP "" "PREFIX" "" ${ARGN})
    if(_ULP_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "Unexpected arguments to ulp_build_binary(): ${_ULP_UNPARSED_ARGUMENTS}")
    endif()

    if(DEFINED _ULP_PREFIX)
        ulp_add_build_binary_targets(${executable} PREFIX "${_ULP_PREFIX}")
    elseif(ULP_PREFIX_APPEND_BIN_NAME)
        set(prefix "ulp_")
        if(DEFINED ULP_VAR_PREFIX)
            set(prefix "${ULP_VAR_PREFIX}")
        endif()
        string(MAKE_C_IDENTIFIER "${prefix}${executable}_" prefix)
        ulp_add_build_binary_targets(${executable} PREFIX "${prefix}")
    else()
        ulp_add_build_binary_targets("${executable}")
    endif()
endfunction()

# Build the single default ULP executable from the main component.
function(__ulp_project_default)
    set(ulp_app_name "${PROJECT_NAME}")

    set(executable_args COMPONENTS main)
    set(binary_args)
    if(NOT BUILD_FSM)
        list(APPEND executable_args MAPFILE_TARGET ${ulp_app_name}_mapfile)
    endif()
    if(DEFINED ULP_VAR_PREFIX AND NOT "${ULP_VAR_PREFIX}" STREQUAL "")
        list(APPEND binary_args PREFIX ${ULP_VAR_PREFIX})
    endif()

    ulp_build_executable(${ulp_app_name} ${executable_args})
    ulp_build_binary(${ulp_app_name} ${binary_args})

    idf_build_generate_metadata(EXECUTABLE ${ulp_app_name})

    if(TARGET "${ulp_app_name}_mapfile")
        idf_create_size_report("${ulp_app_name}_mapfile" TARGET size)
    endif()

    idf_build_generate_depgraph("${ulp_app_name}")
endfunction()

#[[api
.. cmakev2:macro:: ulp_project_default

    .. code-block:: cmake

        ulp_project_default()

    Build a single ULP executable from the ``main`` component and its transitive
    dependencies, the ULP analog of :cmakev2:ref:`idf_project_default`. Calls
    :cmakev2:ref:`ulp_project_init`, then builds the executable (named after
    ``PROJECT_NAME``) with :cmakev2:ref:`ulp_build_executable` and generates its
    embeddable artifacts with :cmakev2:ref:`ulp_build_binary`.
#]]
macro(ulp_project_default)
    ulp_project_init()

    # A single executable is built, so DEFERRED optional-requires resolution is
    # safe and keeps the linked component set minimal.
    idf_build_set_property(IDF_COMPONENT_OPTIONAL_REQUIRES_MODE DEFERRED)

    __ulp_project_default()
endmacro()
