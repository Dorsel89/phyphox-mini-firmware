if(CONFIG_PHYFOB_FOTA)
  target_sources(app PRIVATE fota.c)
  # img_mgmt.h includes MCUboot headers (image format); this interface
  # library carries their include paths.
  target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)
endif()
