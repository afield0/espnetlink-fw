# Pure status LED and vehicle tracking policies. No hardware required.
set(tracker "${CMAKE_CURRENT_LIST_DIR}/../../../components/ha_webhooks")
set(fw_main "${CMAKE_CURRENT_LIST_DIR}/../..")
set(led_dir "${CMAKE_CURRENT_LIST_DIR}/../../../components/led_manager")

idf_component_register(
    SRCS "test_main.c" "test_tracking.c" "test_remote.c" "${tracker}/trail_policy.c" "${tracker}/remote_policy.c" "${tracker}/tracking_policy.c"
         "${fw_main}/main_status_led_policy.c"
    INCLUDE_DIRS "${tracker}" "${fw_main}" "${led_dir}/include"
    REQUIRES unity
)
