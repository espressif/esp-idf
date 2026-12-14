set(app_sources "lp_core_baseline_main.c")

idf_component_register(SRCS ${app_sources}
                       REQUIRES ulp
                       WHOLE_ARCHIVE)

ulp_embed_binary(ulp_main "ulp/main.c" "${app_sources}")
