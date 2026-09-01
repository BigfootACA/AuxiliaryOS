/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_SEARCH_QUERY_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_SEARCH_QUERY_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

extern const char*desktop_shell_search_query_text(const char*storage);
extern int desktop_shell_search_query_set(
	char**storage,size_t*length,size_t*capacity,const char*text
);
extern int desktop_shell_search_query_append(
	char**storage,size_t*length,size_t*capacity,char value
);
extern bool desktop_shell_search_query_truncate(char*storage,size_t*length);
extern void desktop_shell_search_query_clear(char*storage,size_t*length);
extern void desktop_shell_search_query_destroy(
	char**storage,size_t*length,size_t*capacity
);

#ifdef __cplusplus
}
#endif

#endif
