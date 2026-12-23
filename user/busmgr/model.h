/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BUSMGR_MODEL_H
#define AUXILIARYOS_USER_BUSMGR_MODEL_H

#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define BUSMGR_PATH_MAX 256U
#define BUSMGR_NAME_MAX 96U
#define BUSMGR_STATUS_MAX 256U
#define BUSMGR_LOG_COUNT 64U
#define BUSMGR_PENDING_NAMES 64U
#define BUSMGR_LOG_LINE_MAX 512U
#define BUSMGR_LOG_TEXT_MAX (BUSMGR_LOG_COUNT*(BUSMGR_LOG_LINE_MAX-1U)+BUSMGR_LOG_COUNT+1U)

#define BUSMGR_TREE_REFRESH 1U
#define BUSMGR_TREE_SELECTION 2U

typedef enum busmgr_argument_type{
	BUSMGR_ARGUMENT_NONE,
	BUSMGR_ARGUMENT_STRING,
	BUSMGR_ARGUMENT_INTEGER,
	BUSMGR_ARGUMENT_BOOLEAN,
	BUSMGR_ARGUMENT_JSON,
}busmgr_argument_type;

typedef enum busmgr_value_state{
	BUSMGR_VALUE_PRESENT,
	BUSMGR_VALUE_NONE,
	BUSMGR_VALUE_UNAVAILABLE,
	BUSMGR_VALUE_UNREADABLE,
}busmgr_value_state;

typedef enum busmgr_error{
	BUSMGR_ERROR_NONE,
	BUSMGR_ERROR_LIST,
	BUSMGR_ERROR_WATCH,
	BUSMGR_ERROR_NAME_WATCH,
	BUSMGR_ERROR_READ,
	BUSMGR_ERROR_SUBSCRIBE,
}busmgr_error;

typedef enum busmgr_call_kind{
	BUSMGR_CALL_NONE,
	BUSMGR_CALL_VALUE,
	BUSMGR_CALL_INTEGER_EXPECTED,
	BUSMGR_CALL_BOOLEAN_EXPECTED,
	BUSMGR_CALL_JSON_INVALID,
	BUSMGR_CALL_FAILED,
	BUSMGR_CALL_REMOTE_ERROR,
	BUSMGR_CALL_STATUS,
}busmgr_call_kind;

typedef struct busmgr_entry{
	char path[BUSMGR_PATH_MAX];
	char name[BUSMGR_NAME_MAX];
	char*description;
	int64_t kind;
	int64_t pid,uid,gid,mode;
}busmgr_entry;

typedef struct busmgr_property{
	char name[BUSMGR_NAME_MAX];
	char*value;
	busmgr_value_state state;
}busmgr_property;

typedef struct busmgr_name_key{
	char path[BUSMGR_PATH_MAX];
	char name[BUSMGR_NAME_MAX];
	uint16_t kind;
}busmgr_name_key;

typedef struct busmgr_model{
	int bus;
	busmgr_entry*entries;
	size_t count,capacity;
	busmgr_property*properties;
	size_t property_count,property_capacity;
	char filter[128];
	char path[BUSMGR_PATH_MAX];
	char name[BUSMGR_NAME_MAX];
	const char*list_path;
	busmgr_error error;
	int error_code;
	char*call_result;
	busmgr_call_kind call_kind;
	int call_status;
	char channel_path[BUSMGR_PATH_MAX];
	char channel_name[BUSMGR_NAME_MAX];
	char log[BUSMGR_LOG_COUNT][BUSMGR_LOG_LINE_MAX];
	size_t log_first,log_count;
	busmgr_name_key pending_names[BUSMGR_PENDING_NAMES];
	size_t pending_name_count;
	uint64_t call_request,call_result_request,next_call_request;
	int name_watch,property_watch,channel_watch,call_handle;
	int paged;
	int64_t selected_kind;
	bool refresh_due, bg_refresh_due, tree_dirty, tree_selection_dirty,
		details_dirty, log_dirty, call_dirty;
	bool call_pending;
	bool channel_listening;
	uint64_t source_epoch;
	bool mobile;
}busmgr_model;

/* Name notices are watched under prefix; the listing always covers the whole bus. */
extern int busmgr_model_init(busmgr_model*model,int bus,const char*prefix);
extern int busmgr_model_init_deferred(busmgr_model *model, int bus, const char *prefix);
extern void busmgr_model_destroy(busmgr_model*model);
extern int busmgr_refresh(busmgr_model*model);
extern bool busmgr_needs_refresh(const busmgr_model*model);
extern int busmgr_set_filter(busmgr_model*model,const char*filter);
extern int busmgr_select_path(busmgr_model*model,const char*path);
extern int busmgr_select_object(busmgr_model*model,const char*path,const char*name,int64_t kind);
extern unsigned busmgr_take_tree_dirty(busmgr_model*model);
extern int busmgr_call(
	busmgr_model*model,const char*path,const char*name,
	busmgr_argument_type type,const char*text,uint64_t*request
);
extern int busmgr_toggle_channel(busmgr_model*model,const char*path,const char*name);
extern void busmgr_clear_log(busmgr_model*model);
extern bool busmgr_entry_visible(const busmgr_model*model,const busmgr_entry*entry);
extern busmgr_value_state busmgr_property_state(
	const busmgr_model*model,const char*name,const char**value
);
extern bool busmgr_call_result_owned(const busmgr_model*model,uint64_t request);
extern const char*busmgr_log_text(const busmgr_model*model);

#endif
