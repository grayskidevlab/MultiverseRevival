#pragma once

// Desktop socket backends. Other ports keep the original menus and input.
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
#define MVR_LAN 1
#else
#define MVR_LAN 0
#endif
