/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FILE_MANAGER_H
#define AUXILIARYOS_GUI_FILE_MANAGER_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/text-edit.h>
#include<sys/window.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_FILE_MANAGER_PATH_MAX       4096U
#define GUI_FILE_MANAGER_NAME_MAX       256U
#define GUI_FILE_MANAGER_PAGE_CAPACITY  256U
#define GUI_FILE_MANAGER_READ_BATCH     32U
#define GUI_FILE_MANAGER_SELECTION_WORDS \
	((GUI_FILE_MANAGER_PAGE_CAPACITY+31U)/32U)

typedef enum gui_file_manager_entry_type gui_file_manager_entry_type;
typedef enum gui_file_manager_sort_field gui_file_manager_sort_field;
typedef enum gui_file_manager_sort_direction gui_file_manager_sort_direction;
typedef enum gui_file_manager_view_mode gui_file_manager_view_mode;
typedef enum gui_file_manager_selection_mode gui_file_manager_selection_mode;
typedef enum gui_file_manager_action gui_file_manager_action;
typedef enum gui_file_manager_prompt_action gui_file_manager_prompt_action;
typedef enum gui_file_manager_backend_action gui_file_manager_backend_action;
typedef struct gui_file_manager_entry gui_file_manager_entry;
typedef struct gui_file_manager_backend_ops gui_file_manager_backend_ops;
typedef struct gui_file_manager_history gui_file_manager_history;
typedef struct gui_file_manager_model gui_file_manager_model;
typedef struct gui_file_manager_confirmation gui_file_manager_confirmation;
typedef struct gui_file_manager_error gui_file_manager_error;
typedef struct gui_file_manager_prompt gui_file_manager_prompt;
typedef struct gui_file_manager_chooser gui_file_manager_chooser;
typedef struct gui_file_manager_event gui_file_manager_event;
typedef struct gui_file_manager gui_file_manager;

enum gui_file_manager_entry_type{
	GUI_FILE_MANAGER_ENTRY_UNKNOWN,
	GUI_FILE_MANAGER_ENTRY_FILE,
	GUI_FILE_MANAGER_ENTRY_DIRECTORY,
	GUI_FILE_MANAGER_ENTRY_SYMLINK,
	GUI_FILE_MANAGER_ENTRY_DEVICE,
	GUI_FILE_MANAGER_ENTRY_FIFO,
	GUI_FILE_MANAGER_ENTRY_SOCKET,
};

enum gui_file_manager_sort_field{
	GUI_FILE_MANAGER_SORT_NAME,
	GUI_FILE_MANAGER_SORT_SIZE,
	GUI_FILE_MANAGER_SORT_TYPE,
	GUI_FILE_MANAGER_SORT_MODIFIED,
};

enum gui_file_manager_sort_direction{
	GUI_FILE_MANAGER_SORT_ASCENDING,
	GUI_FILE_MANAGER_SORT_DESCENDING,
};

enum gui_file_manager_view_mode{
	GUI_FILE_MANAGER_VIEW_LIST,
	GUI_FILE_MANAGER_VIEW_GRID,
};

enum gui_file_manager_selection_mode{
	GUI_FILE_MANAGER_SELECT_REPLACE,
	GUI_FILE_MANAGER_SELECT_TOGGLE,
	GUI_FILE_MANAGER_SELECT_RANGE,
};

enum gui_file_manager_action{
	GUI_FILE_MANAGER_ACTION_BACK,
	GUI_FILE_MANAGER_ACTION_FORWARD,
	GUI_FILE_MANAGER_ACTION_UP,
	GUI_FILE_MANAGER_ACTION_REFRESH,
	GUI_FILE_MANAGER_ACTION_NEXT_PAGE,
	GUI_FILE_MANAGER_ACTION_PREVIOUS_PAGE,
	GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN,
	GUI_FILE_MANAGER_ACTION_LIST_VIEW,
	GUI_FILE_MANAGER_ACTION_GRID_VIEW,
	GUI_FILE_MANAGER_ACTION_SELECT,
	GUI_FILE_MANAGER_ACTION_ACTIVATE,
	GUI_FILE_MANAGER_ACTION_CREATE_DIRECTORY,
	GUI_FILE_MANAGER_ACTION_RENAME,
	GUI_FILE_MANAGER_ACTION_COPY,
	GUI_FILE_MANAGER_ACTION_MOVE,
	GUI_FILE_MANAGER_ACTION_DELETE,
	GUI_FILE_MANAGER_ACTION_CONFIRM,
	GUI_FILE_MANAGER_ACTION_CANCEL,
	GUI_FILE_MANAGER_ACTION_SELECT_ALL,
	GUI_FILE_MANAGER_ACTION_SELECT_FIRST,
	GUI_FILE_MANAGER_ACTION_SELECT_LAST,
	GUI_FILE_MANAGER_ACTION_SELECT_PREVIOUS,
	GUI_FILE_MANAGER_ACTION_SELECT_NEXT,
	GUI_FILE_MANAGER_ACTION_SELECT_PAGE_UP,
	GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN,
	/* Open the folder chooser; index selects copy (0) or move (1). */
	GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,
	GUI_FILE_MANAGER_ACTION_CHOOSER_ACTIVATE,
	GUI_FILE_MANAGER_ACTION_CHOOSER_BACK,
	GUI_FILE_MANAGER_ACTION_CHOOSER_CONFIRM,
	GUI_FILE_MANAGER_ACTION_CHOOSER_CANCEL,
	/* Pass the selected path, or a ramdisk request, to the backend. */
	GUI_FILE_MANAGER_ACTION_MOUNT_SELECTED,
	GUI_FILE_MANAGER_ACTION_RAMDISK,
};

enum gui_file_manager_backend_action{
	GUI_FILE_MANAGER_BACKEND_MOUNT,
	GUI_FILE_MANAGER_BACKEND_RAMDISK,
};

enum gui_file_manager_prompt_action{
	GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY,
	GUI_FILE_MANAGER_PROMPT_RENAME,
	GUI_FILE_MANAGER_PROMPT_COPY,
	GUI_FILE_MANAGER_PROMPT_MOVE,
	GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION,
};

struct gui_file_manager_entry{
	char name[GUI_FILE_MANAGER_NAME_MAX];
	gui_file_manager_entry_type type;
	uint32_t mode;
	uint64_t inode;
	uint64_t size;
	int64_t modified;
	uint64_t order;
	bool selected;
};

struct gui_file_manager_backend_ops{
	int(*directory_open)(void*opaque,const char*path,void**handle);
	int(*directory_read)(
		void*opaque,void*handle,gui_file_manager_entry*entries,
		size_t capacity,size_t*count,bool*done
	);
	int(*directory_close)(void*opaque,void*handle);
	int(*make_directory)(void*opaque,const char*path);
	/*
	 * Never replaces an entry. left holds GUI_FILE_MANAGER_PATH_MAX bytes and
	 * arrives empty; a failure that leaves the source under yet another name
	 * returns that path in it.
	 */
	int(*rename_path)(
		void*opaque,const char*source,const char*destination,char*left
	);
	int(*copy_path)(
		void*opaque,const char*source,const char*destination,
		gui_file_manager_entry_type type
	);
	/*
	 * To another filesystem, where rename_path fails with EXDEV. Removes from
	 * source only what was copied; once all of it was, a failure to remove
	 * the source leaves the copy.
	 */
	int(*move_path)(
		void*opaque,const char*source,const char*destination,
		gui_file_manager_entry_type type
	);
	int(*remove_path)(
		void*opaque,const char*path,gui_file_manager_entry_type type
	);
	int(*open_path)(
		void*opaque,const char*path,gui_file_manager_entry_type type
	);
	int(*run_action)(
		void*opaque,const char*path,gui_file_manager_backend_action action
	);
};

struct gui_file_manager_history{
	char**paths;
	size_t count;
	size_t current;
	size_t capacity;
};

struct gui_file_manager_model{
	gui_file_manager_entry entries[GUI_FILE_MANAGER_PAGE_CAPACITY];
	size_t count;
	size_t selected_count;
	size_t selection_anchor;
	size_t selection_cursor;
	gui_file_manager_sort_field sort_field;
	gui_file_manager_sort_direction sort_direction;
	gui_file_manager_view_mode view_mode;
	bool show_hidden;
	bool source_done;
	uint64_t page_start;
	uint64_t generation,source_epoch;
};

struct gui_file_manager_confirmation{
	bool visible;
	uint64_t token;
	uint64_t generation;
	uint32_t selection[GUI_FILE_MANAGER_SELECTION_WORDS];
	size_t count;
};

struct gui_file_manager_error{
	bool visible;
	int code;
	char operation[32];
	char path[GUI_FILE_MANAGER_PATH_MAX];
};

struct gui_file_manager_prompt{
	bool visible;
	gui_file_manager_prompt_action action;
	char text[GUI_FILE_MANAGER_PATH_MAX];
	gui_text_edit edit;
};

/* Browsable folder picker used to choose copy and move destinations. */
struct gui_file_manager_chooser{
	bool visible;
	/* True when the chosen folder is a move destination. */
	bool move;
	char path[GUI_FILE_MANAGER_PATH_MAX];
	void*directory_handle;
	gui_file_manager_model model;
};

struct gui_file_manager_event{
	gui_file_manager_action action;
	size_t index;
	gui_file_manager_selection_mode selection_mode;
	uint64_t token;
	const char*text;
};

struct gui_file_manager{
	const gui_file_manager_backend_ops*backend;
	void*backend_opaque;
	void*directory_handle;
	gui_file_manager_model model;
	gui_file_manager_history history;
	gui_file_manager_confirmation confirmation;
	gui_file_manager_error error;
	gui_file_manager_prompt prompt;
	gui_file_manager_chooser chooser;
	char current_path[GUI_FILE_MANAGER_PATH_MAX];
	uint64_t next_confirmation_token;
	uint64_t source_order;
};

extern int gui_file_manager_path_normalize(
	const char*path,char*output,size_t output_size
);
extern int gui_file_manager_path_join(
	const char*directory,const char*name,char*output,size_t output_size
);
extern int gui_file_manager_path_parent(
	const char*path,char*output,size_t output_size
);
extern size_t gui_file_manager_breadcrumb_count(const char*path);
extern int gui_file_manager_breadcrumb(
	const char*path,size_t index,char*label,size_t label_size,
	char*target,size_t target_size
);

extern void gui_file_manager_history_init(gui_file_manager_history*history);
extern void gui_file_manager_history_destroy(gui_file_manager_history*history);
extern int gui_file_manager_history_push(
	gui_file_manager_history*history,const char*path
);
extern const char*gui_file_manager_history_back(gui_file_manager_history*history);
extern const char*gui_file_manager_history_forward(gui_file_manager_history*history);
extern const char*gui_file_manager_history_current(
	const gui_file_manager_history*history
);

extern void gui_file_manager_model_init(gui_file_manager_model*model);
extern void gui_file_manager_model_clear(gui_file_manager_model*model);
extern int gui_file_manager_model_append(
	gui_file_manager_model*model,const gui_file_manager_entry*entries,size_t count
);
/* The order of the listing: directories first, then by field, name and order. */
extern int gui_file_manager_entry_compare(
	const gui_file_manager_entry*left,const gui_file_manager_entry*right,
	gui_file_manager_sort_field field,gui_file_manager_sort_direction direction
);
extern int gui_file_manager_model_sort(
	gui_file_manager_model*model,gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction
);
extern int gui_file_manager_model_select(
	gui_file_manager_model*model,size_t index,
	gui_file_manager_selection_mode mode
);
extern int gui_file_manager_model_select_all(gui_file_manager_model*model);
extern void gui_file_manager_model_clear_selection(gui_file_manager_model*model);

extern int gui_file_manager_init(
	gui_file_manager*manager,const gui_file_manager_backend_ops*backend,
	void*backend_opaque
);
extern int gui_file_manager_destroy(gui_file_manager*manager);
extern int gui_file_manager_open_directory(
	gui_file_manager*manager,const char*path,bool remember
);
extern int gui_file_manager_reload(gui_file_manager*manager);
extern int gui_file_manager_load_more(gui_file_manager*manager);
extern int gui_file_manager_next_page(gui_file_manager*manager);
extern int gui_file_manager_previous_page(gui_file_manager*manager);
extern int gui_file_manager_dispatch(
	gui_file_manager*manager,const gui_file_manager_event*event
);
extern void gui_file_manager_clear_error(gui_file_manager*manager);
extern int gui_file_manager_begin_prompt(
	gui_file_manager*manager,gui_file_manager_prompt_action action
);
extern int gui_file_manager_submit_prompt(gui_file_manager*manager);
extern void gui_file_manager_cancel_prompt(gui_file_manager*manager);

extern int gui_file_manager_create_directory(
	gui_file_manager*manager,const char*name
);
extern int gui_file_manager_rename_selection(
	gui_file_manager*manager,const char*name
);
extern int gui_file_manager_copy_selection(
	gui_file_manager*manager,const char*destination
);
extern int gui_file_manager_move_selection(
	gui_file_manager*manager,const char*destination
);
extern int gui_file_manager_request_delete(gui_file_manager*manager);
extern int gui_file_manager_confirm_delete(
	gui_file_manager*manager,uint64_t token
);
extern void gui_file_manager_cancel_confirmation(gui_file_manager*manager);

extern bool gui_file_manager_path_mountable(const char*path);
extern int gui_file_manager_mount_selected(gui_file_manager*manager);
extern int gui_file_manager_ramdisk(gui_file_manager*manager);

extern int gui_file_manager_chooser_open(gui_file_manager*manager,bool move);
extern int gui_file_manager_chooser_activate(
	gui_file_manager*manager,size_t index
);
extern int gui_file_manager_chooser_back(gui_file_manager*manager);
extern int gui_file_manager_chooser_confirm(gui_file_manager*manager);
extern void gui_file_manager_chooser_cancel(gui_file_manager*manager);

extern const gui_file_manager_backend_ops*gui_file_manager_posix_backend(void);

#ifdef __cplusplus
}
#endif

#endif
