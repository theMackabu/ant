#ifdef INTL_DN_STYLE
INTL_DN_STYLE("narrow")
INTL_DN_STYLE("short")
INTL_DN_STYLE("long")
#undef INTL_DN_STYLE
#endif

#ifdef INTL_DN_FALLBACK
INTL_DN_FALLBACK("code")
INTL_DN_FALLBACK("none")
#undef INTL_DN_FALLBACK
#endif

#ifdef INTL_DN_LANGUAGE_DISPLAY
INTL_DN_LANGUAGE_DISPLAY("dialect")
INTL_DN_LANGUAGE_DISPLAY("standard")
#undef INTL_DN_LANGUAGE_DISPLAY
#endif

#ifdef INTL_DN_TYPE
INTL_DN_TYPE(LANGUAGE, "language")
INTL_DN_TYPE(REGION, "region")
INTL_DN_TYPE(SCRIPT, "script")
INTL_DN_TYPE(CURRENCY, "currency")
INTL_DN_TYPE(CALENDAR, "calendar")
INTL_DN_TYPE(DATE_TIME_FIELD, "dateTimeField")
#undef INTL_DN_TYPE
#endif

#ifdef INTL_DN_CALENDAR
INTL_DN_CALENDAR("buddhist", "Buddhist Calendar")
INTL_DN_CALENDAR("chinese", "Chinese Calendar")
INTL_DN_CALENDAR("coptic", "Coptic Calendar")
INTL_DN_CALENDAR("dangi", "Dangi Calendar")
INTL_DN_CALENDAR("ethioaa", "Ethiopic Amete Alem Calendar")
INTL_DN_CALENDAR("ethiopic", "Ethiopic Calendar")
INTL_DN_CALENDAR("gregory", "Gregorian Calendar")
INTL_DN_CALENDAR("hebrew", "Hebrew Calendar")
INTL_DN_CALENDAR("indian", "Indian National Calendar")
INTL_DN_CALENDAR("islamic", "Hijri Calendar")
INTL_DN_CALENDAR("islamic-civil", "Hijri Calendar (tabular, civil epoch)")
INTL_DN_CALENDAR("islamic-rgsa", "Hijri Calendar (Saudi Arabia, sighting)")
INTL_DN_CALENDAR("islamic-tbla", "Hijri Calendar (tabular, astronomical epoch)")
INTL_DN_CALENDAR("islamic-umalqura", "Hijri Calendar (Umm al-Qura)")
INTL_DN_CALENDAR("iso8601", "ISO-8601 Calendar")
INTL_DN_CALENDAR("japanese", "Japanese Calendar")
INTL_DN_CALENDAR("persian", "Persian Calendar")
INTL_DN_CALENDAR("roc", "Minguo Calendar")
#undef INTL_DN_CALENDAR
#endif

#ifdef INTL_DN_FIELD
INTL_DN_FIELD("era", "era", "era", "era")
INTL_DN_FIELD("year", "yr", "yr.", "year")
INTL_DN_FIELD("quarter", "qtr", "qtr.", "quarter")
INTL_DN_FIELD("month", "mo", "mo.", "month")
INTL_DN_FIELD("weekOfYear", "wk", "wk.", "week")
INTL_DN_FIELD("weekday", "day of wk", "day of wk.", "day of the week")
INTL_DN_FIELD("day", "day", "day", "day")
INTL_DN_FIELD("dayPeriod", "AM/PM", "AM/PM", "AM/PM")
INTL_DN_FIELD("hour", "hr", "hr.", "hour")
INTL_DN_FIELD("minute", "min", "min.", "minute")
INTL_DN_FIELD("second", "sec", "sec.", "second")
INTL_DN_FIELD("timeZoneName", "zone", "zone", "time zone")
#undef INTL_DN_FIELD
#endif
