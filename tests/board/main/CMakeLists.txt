file(GLOB_RECURSE LVGL $ENV{LVGL_DIR}/src/*.c)
idf_component_register(SRCS main.cpp my_animations.cpp ${LVGL} INCLUDE_DIRS . $ENV{LVGL_DIR} $ENV{LVGL_DIR}/.. ../../lvgl
    REQUIRES esp_eth esp_netif esp_event esp_timer lwip esp_psram esp_driver_i2s esp_driver_gpio esp_hw_support fatfs vfs wear_levelling)
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_CONF_INCLUDE_SIMPLE LVV_OWN_SOUND LV_MEM_SIZE=65536U)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format)
set_source_files_properties(my_animations.cpp PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wno-missing-field-initializers")
foreach(f open read lseek close opendir readdir closedir fopen)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()
