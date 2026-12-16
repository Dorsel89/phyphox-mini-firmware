target_sources(app PRIVATE battery_curve.c)
target_sources_ifdef(CONFIG_PHYFOB_BATTERY app PRIVATE battery.c)
