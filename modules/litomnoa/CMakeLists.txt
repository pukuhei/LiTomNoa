zephyr_library_named(litomnoa)
zephyr_library_sources(src/adc_lock.c src/battery.c src/wake.c)
zephyr_include_directories(include)
zephyr_include_directories(${APPLICATION_SOURCE_DIR}/module/drivers/sensor/battery)
# ZMK v0.4: ZMKの見出し（zmk/*.h）を使うファイルはappに入れる（LiTomと同じ、決定201）。
target_sources_ifdef(CONFIG_LITOM_PREFER_USB_ENDPOINT_ON_READY app PRIVATE src/prefer_usb_endpoint.c)
target_sources_ifdef(CONFIG_LITOM_AUTO_MOUSE_LAYER app PRIVATE src/auto_mouse_layer.c)
target_sources_ifdef(CONFIG_LITOMNOA_BATTERY_OLED app PRIVATE src/battery_oled.c)  # decision 236
target_sources_ifdef(CONFIG_LITOMNOA_BATTERY_COUNT app PRIVATE src/battery_count.c)  # decision 242
if(CONFIG_LITOMNOA_BATTERY_COUNT AND CONFIG_ZMK_CUSTOM_SETTINGS)
  target_sources(app PRIVATE src/battery_settings.c)  # decision 242
endif()
zephyr_library_sources_ifdef(CONFIG_LITOMNOA_DEBUG_FAULT src/debug_fault.c)
