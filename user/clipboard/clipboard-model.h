/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CLIPBOARD_MODEL_H
#define AUXILIARYOS_USER_CLIPBOARD_MODEL_H

#include<ipcbus-value.h>
#include<stdbool.h>
#include<stddef.h>

/* Newest first, one entry for each recent distinct selection. */
#define CLIPBOARD_HISTORY_MAX 16U
/* A history entry is bounded; the system clipboard itself is not. */
#define CLIPBOARD_ITEM_MAX 1024U

typedef struct clipboard_history{
	char*items[CLIPBOARD_HISTORY_MAX];
	size_t count;
}clipboard_history;

extern void clipboard_history_init(clipboard_history*history);
extern void clipboard_history_destroy(clipboard_history*history);
extern int clipboard_history_clone(
	clipboard_history*destination,const clipboard_history*source
);
extern int clipboard_history_commit(
	clipboard_history*history,clipboard_history*staged,
	int(*save)(const clipboard_history*,void*),void*opaque
);
/* Rejects entries longer than CLIPBOARD_ITEM_MAX bytes. */
extern int clipboard_history_push(
	clipboard_history*history,const char*text,size_t length
);
extern int clipboard_history_remove(clipboard_history*history,size_t index);
extern int clipboard_history_set(
	clipboard_history*history,size_t index,const char*text,size_t length
);
extern const char*clipboard_history_at(
	const clipboard_history*history,size_t index
);
/* Copies a selection, truncating to capacity; returns its stored length. */
extern size_t clipboard_text_copy(
	char*destination,size_t capacity,const char*text,size_t length
);
extern ipcbus_value*clipboard_history_to_value(const clipboard_history*history);
extern int clipboard_history_from_value(
	clipboard_history*history,const ipcbus_value*value
);

#endif
