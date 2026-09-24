# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

project(lwip_filtered_host)

# Inject IP output hooks into the lwIP build (see main/lwip_hooks.h).
idf_component_get_property(lwip lwip COMPONENT_LIB)
target_compile_options(${lwip} PRIVATE "-I${PROJECT_DIR}/main")
target_compile_definitions(${lwip} PRIVATE "-DESP_IDF_LWIP_HOOK_FILENAME=\"lwip_hooks.h\"")

# Keep hook object files from being discarded by --gc-sections.
if(CONFIG_LWIP_IPV4)
    target_link_libraries(${project_elf} PRIVATE "-Wl,-u,example_lwip_hook_ip4_output")
endif()
if(CONFIG_LWIP_IPV6)
    target_link_libraries(${project_elf} PRIVATE "-Wl,-u,example_lwip_hook_ip6_output")
endif()
