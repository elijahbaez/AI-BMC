idf_component_register(
    SRCS
        "app_main.c"
        "cdc_cli.c"
        "nvs_fault_log.c"
        "power_task.c"
    INCLUDE_DIRS "."
    REQUIRES
        power_fsm
        nvs_flash
        esp_driver_gpio
        esp_timer
)
