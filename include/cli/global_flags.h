#ifdef CLI_GLOBAL_FLAG
CLI_GLOBAL_FLAG(VERBOSE,   "V",  "verbose",   NULL,    "enable verbose output")
CLI_GLOBAL_FLAG(NO_COLOR,  NULL, "no-color",  NULL,    "disable colored output")
CLI_GLOBAL_FLAG(CAGE_SIZE, NULL, "cage-size", "<GiB>", "pointer cage reservation shared by all isolates (default 32)")
#undef CLI_GLOBAL_FLAG
#endif
