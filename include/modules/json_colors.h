#ifdef JSON_COLOR
JSON_COLOR(KEY,      "\x1b[0m")
JSON_COLOR(STRING,   "\x1b[32m")
JSON_COLOR(NUMBER,   "\x1b[33m")
JSON_COLOR(BOOL,     "\x1b[35m")
JSON_COLOR(NULL,     "\x1b[90m")
JSON_COLOR(BRACE,    "\x1b[37m")
JSON_COLOR(FUNC,     "\x1b[36m")
JSON_COLOR(TAG,      "\x1b[34m")
JSON_COLOR(REF,      "\x1b[90m")
JSON_COLOR(PROPERTY, "\x1b[35m")
#undef JSON_COLOR
#endif
