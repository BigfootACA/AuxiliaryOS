/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BUSMGR_VIEW_H
#define AUXILIARYOS_USER_BUSMGR_VIEW_H

#include"model.h"

/* What the object tree shows and the messages of the model, for both Bus Manager views. */

/* A message to translate: a format and, at most, one argument for it. */
typedef struct busmgr_message{
	const char*format;
	/* NULL when the format takes no string. */
	const char*text;
	bool translate_text;
	int number;
}busmgr_message;

typedef struct busmgr_tree_sink{
	/* header: the entry stands for its path, above the matches of that path. */
	void(*entry)(const busmgr_entry*entry,bool header,void*opaque);
	/* False when the folder is listed already. */
	bool(*folder)(const char*name,const char*path,void*opaque);
	void*opaque;
}busmgr_tree_sink;

/* The members and folders of dir, or every match of the filter. Returns the count without headers. */
extern size_t busmgr_tree_build(const busmgr_model*model,const char*dir,const busmgr_tree_sink*sink);
extern const char*busmgr_error_reason(int error);
/* format is NULL when the model has no error. */
extern busmgr_message busmgr_model_error_message(const busmgr_model*model);
/* format is NULL when text is the result itself. */
extern busmgr_message busmgr_call_message(const busmgr_model*model);

#endif
