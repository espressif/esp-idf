# This must be set explicitly in ESP-IDF environment
set(CMAKE_CXX_SCAN_FOR_MODULES TRUE)

idf_component_register(
    SRCS "example_module_impl.cpp" "modules_example_main.cpp"
)
target_sources(${COMPONENT_LIB} PRIVATE
    FILE_SET CXX_MODULES
    FILES example_module.cppm
)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
