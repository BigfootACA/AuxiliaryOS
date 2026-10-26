/* AuxiliaryOS build profile for the imported hivex C library. */
#ifndef HIVEX_AUXILIARYOS_CONFIG_H
#define HIVEX_AUXILIARYOS_CONFIG_H

#include <stdint.h>

#define ENABLE_NLS 0
#define HAVE_ENDIAN_H 1
#define HAVE_MMAP 1
#define ICONV_CONST
#ifndef SIZE_MAX
#define SIZE_MAX (~(size_t)0)
#endif

#endif
