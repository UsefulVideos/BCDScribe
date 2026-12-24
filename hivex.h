#pragma once

#if !defined(_WIN32) && defined(__has_include_next)
#include_next <hivex.h>
#else
#include "bcd_win32_hive.h"
#endif
