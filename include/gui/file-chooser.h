/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FILE_CHOOSER_H
#define AUXILIARYOS_GUI_FILE_CHOOSER_H

#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define GUI_FILE_CHOOSER_PATH_MAX 4096U
#define GUI_FILE_CHOOSER_FILES_MAX 32U
#define GUI_FILE_CHOOSER_FILTERS_MAX 16U
#define GUI_FILE_CHOOSER_FILTER_NAME_MAX 64U
#define GUI_FILE_CHOOSER_NAME_MAX 256U
#define GUI_FILE_CHOOSER_SAVE_MAX (1024U*1024U)
#define GUI_FILE_CHOOSER_URI_MAX 128U

typedef enum gui_file_chooser_mode{
	GUI_FILE_CHOOSER_OPEN,
	GUI_FILE_CHOOSER_SAVE,
	GUI_FILE_CHOOSER_FOLDER,
}gui_file_chooser_mode;

/*
 * A package may only open files, and save with writable set. It is refused
 * outside a desktop session, and its path is the name of the file alone; use the
 * file through fd.
 */
typedef struct gui_file_chooser_file{
	char path[GUI_FILE_CHOOSER_PATH_MAX];
	char uri[GUI_FILE_CHOOSER_URI_MAX];
	/* Open, folder and writable results own fd; other save results own dirfd and name. */
	int fd;
	int dirfd;
	char name[GUI_FILE_CHOOSER_NAME_MAX];
}gui_file_chooser_file;

typedef struct gui_file_chooser_result{
	gui_file_chooser_file*files;
	size_t count;
}gui_file_chooser_result;

typedef struct gui_file_chooser_call gui_file_chooser_call;

typedef void(*gui_file_chooser_done_fn)(
	void*opaque,int error,const gui_file_chooser_result*result
);

struct gui_file_chooser_options{
	gui_file_chooser_mode mode;
	const char*title;
	const char*current_folder;
	const char*current_name;
	const char*package;
	const char*task;
	bool multiple;
	/*
	 * Open or save one file for reading and writing, after the user agreed to
	 * it. An existing file keeps its contents, so cut one that is replaced with
	 * ftruncate(). A package needs aux.permission.portal.files.write.
	 */
	bool writable;
	/*
	 * Filters are case-insensitive POSIX extended regular expressions
	 * matched against each filename. Filters cannot contain '{'; counted
	 * repetitions are excluded to bound compilation. Newlines and carriage
	 * returns are escaped as `\n` and `\r` in the filter menu. MIME types
	 * are unsupported.
	 */
	const char*const*filters;
	size_t filter_count;
};

/*
 * Returns an opaque pending request, not an ipcbus handle. Close it only with
 * gui_file_chooser_cancel(); ipcbus_close() cannot release its context. The
 * request is invalid after done runs.
 */
extern gui_file_chooser_call*gui_file_chooser_request(
	int bus,const struct gui_file_chooser_options*options,
	gui_file_chooser_done_fn done,void*opaque
);
/*
 * Cancels the pending request and releases its context. done is called once
 * with ECANCELED before this returns. The request is invalid afterwards.
 */
extern int gui_file_chooser_cancel(gui_file_chooser_call*call);
/* Opens a regular file through portal with the caller's kernel-stamped ids. */
extern int gui_file_chooser_open_path(int bus,const char*path);
extern int gui_file_chooser_save_path(int bus,const char*path,const char*text,
	size_t length);
extern int gui_file_chooser_save_at(int bus,int dirfd,const char*name,
	const char*text,size_t length);
/* The callback owns each returned fd and must close it. */

#endif
