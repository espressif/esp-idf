idf_component_register(SRCS "sensor_main.c"
                       REQUIRES sample_buffer)

# Linker script template processed by ldgen, where the placement given in
# sample_buffer.lf is resolved.
target_linker_script(${COMPONENT_NAME} INTERFACE sensor_sections.ld.in
                     PROCESS "${CMAKE_CURRENT_BINARY_DIR}/sensor_sections.ld")
