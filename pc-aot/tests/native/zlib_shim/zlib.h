/* SPDX-License-Identifier: GPL-3.0-only
 * Test-only stand-in for <zlib.h> on a machine that has the zlib runtime (libz.so.1) but no development
 * headers: just the one function bsa_classic.c uses, with zlib's own signature. Not used for any build
 * of the app (Apple's SDK and the CI runners have the real header). */
#pragma once
typedef unsigned long uLong;
typedef unsigned long uLongf;
typedef unsigned char Bytef;
#define Z_OK 0
int uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
