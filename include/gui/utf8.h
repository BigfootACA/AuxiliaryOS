/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_UTF8_H
#define AUXILIARYOS_GUI_UTF8_H

#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

/* Decodes the code point at text: *used bytes long; -1 and EILSEQ for a malformed sequence. */
extern int gui_utf8_decode(
	const char*text,size_t length,size_t*used,uint32_t*code
);

#ifdef __cplusplus
}
#endif

#endif
