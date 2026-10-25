/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_OF_MATCH_H
#define KERNEL_OF_MATCH_H

typedef struct of_match{
	const char*compatible;
	const void*data;
}of_match;
#define HAVE_of_match

/* Host descriptions need compatibles, not runtime profile objects. */
#ifdef ACPI_DT_HOST
#define OF_MATCH(compatible,data) {compatible,NULL}
#else
#define OF_MATCH(compatible,data) {compatible,data}
#endif

#endif
