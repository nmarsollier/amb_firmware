# main component — sources and REQUIRES grouped by module.
idf_component_register(
        SRCS
        "main.c"

        "i2c_bus/i2c_bus.c"

        "accelerometer/accelerometer_init.c"
        "accelerometer/accelerometer_fifo.c"

        "sht31/sht31_init.c"
        "sht31/sht31_read.c"

        "environment/environment.c"
        "vibration/vibration.c"

        "led/led_init.c"
        "led/led_set_state.c"
        "led/led_update.c"
        "led/led_beacon.c"

        "usb_cdc/usb_cdc_init.c"
        "usb_cdc/usb_cdc_rx.c"
        "usb_cdc/usb_cdc_tx.c"

        "proto/proto_init.c"
        "proto/proto_line.c"
        "proto/proto_csv.c"
        "proto/proto_frame.c"
        "proto/proto_dispatch.c"
        "proto/proto_session.c"
        "proto/proto_state.c"
        "proto/proto_action.c"

        "runtime/runtime_setup.c"
        "runtime/runtime_loop.c"

        INCLUDE_DIRS
        "."
        "config"
        "i2c_bus"
        "accelerometer"
        "sht31"
        "environment"
        "vibration"
        "led"
        "usb_cdc"
        "proto"
        "runtime"

        REQUIRES
        esp_timer
        esp_driver_i2c
        esp_driver_gpio
        esp_driver_rmt
)
