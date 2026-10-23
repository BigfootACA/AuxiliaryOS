/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * What Mini-XML's configure step would have written for this build. Without
 * HAVE_PTHREAD_H it keeps its error callback and entity table in one static
 * global, as a single-threaded program needs.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

#define MXML_VERSION "Mini-XML v3.3"
#define HAVE_LONG_LONG 1
#define HAVE_SNPRINTF 1
#define HAVE_VASPRINTF 1
#define HAVE_VSNPRINTF 1
#define HAVE_STRDUP 1
#define HAVE_STRLCAT 1
#define HAVE_STRLCPY 1

extern char *_mxml_strdupf(const char *, ...);
extern char *_mxml_vstrdupf(const char *, va_list);
