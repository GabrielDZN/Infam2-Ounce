#pragma once
/* The text console's picture (hz_console.c): 1280x720, one 0x00BBGGRR value a pixel. */
#include <stdint.h>
/* The frame consoleUpdate(NULL) will show next, `stride` pixels a row; it keeps what was drawn before. NULL = the console
 * has no screen. Only for the thread that owns the console. */
uint32_t *hz_console_pixels(uint32_t *stride);
