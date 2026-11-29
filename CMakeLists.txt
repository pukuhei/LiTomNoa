if(CONFIG_SHIELD_LITOMNOA_LEFT OR CONFIG_SHIELD_LITOMNOA_RIGHT)
  add_subdirectory(modules/zmk-driver-kscan-he)
  add_subdirectory(modules/litomnoa)
endif()
