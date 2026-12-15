target_sources(app PRIVATE datalog.c datalog_record.c motionlog_record.c ring.c envlog.c)
target_sources_ifdef(CONFIG_PHYFOB_MOTIONLOG app PRIVATE motionlog.c motionlog_sm.c)
