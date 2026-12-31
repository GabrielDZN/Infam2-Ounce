#pragma once
/* A QR code (ISO/IEC 18004) of bytes: versions 1 to 20, error correction M where it costs no larger symbol, else L. Plain C (hz_qr.c). */
#include <stdint.h>
enum { HZ_QR_MAX = 97 };   /* modules a side of version 20 */
/* Fills cell[y * side + x] with 1 = dark and returns the side in modules (without the light border of 4 it needs), 0 = too long. */
int hz_qr_make(const char *text, uint8_t cell[HZ_QR_MAX * HZ_QR_MAX]);
