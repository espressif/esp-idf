idf_component_register(SRCS "parlio_simulate_example_main.c" "lvgl_port.c" "lvgl_demo_ui.c"
                       PRIV_REQUIRES esp_driver_gpio esp_driver_parlio esp_lcd esp_timer
                       INCLUDE_DIRS ".")

# Locate the LVGL component so the build can run its image converter.
idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
idf_build_get_property(python PYTHON)

# The source PNG images are kept under images/.
# Convert them into LZ4-compressed LVGL binary images with LVGLImage.py.
# Write the generated .bin files under the build directory so the repository stays clean.
# Pack those .bin files into the LittleFS partition image afterwards.
set(IMAGE_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/images")
set(IMAGE_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/images/binary")

file(MAKE_DIRECTORY "${IMAGE_BIN_DIR}")
file(GLOB IMAGE_PNGS "${IMAGE_SRC_DIR}/*.png")

set(IMAGE_BINS)
foreach(png ${IMAGE_PNGS})
    get_filename_component(name "${png}" NAME_WE)
    set(bin "${IMAGE_BIN_DIR}/${name}.bin")
    list(APPEND IMAGE_BINS "${bin}")
    add_custom_command(
        OUTPUT "${bin}"
        COMMAND ${python} "${lvgl_dir}/scripts/LVGLImage.py"
                --ofmt BIN --cf RGB565A8 --compress LZ4
                -o "${IMAGE_BIN_DIR}" "${png}"
        DEPENDS "${png}"
        COMMENT "Generate LVGL binary image ${name}.bin"
        VERBATIM)
endforeach()

if(IMAGE_BINS)
    add_custom_target(lvgl_image_bins ALL DEPENDS ${IMAGE_BINS})
endif()

# The LittleFS image depends on the conversion step so the .bin files exist first.
if(IMAGE_BINS)
    littlefs_create_partition_image(storage "${IMAGE_BIN_DIR}" FLASH_IN_PROJECT DEPENDS lvgl_image_bins)
else()
    littlefs_create_partition_image(storage "${IMAGE_BIN_DIR}" FLASH_IN_PROJECT)
endif()
