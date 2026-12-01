idf_component_register(SRCS "lp_core_own_config_main.c"
                       REQUIRES ulp)

# The sensor program runs on the LP core. It is a subproject with components
# and a configuration of its own, kept in main/sensor/sdkconfig. Its binary is
# embedded into the application image.
ulp_subproject_add("sensor" "${CMAKE_CURRENT_LIST_DIR}/sensor/")
