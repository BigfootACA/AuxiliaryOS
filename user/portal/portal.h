/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PORTAL_H
#define AUXILIARYOS_PORTAL_H
#include<ipcbus.h>
#include<gui/file-chooser.h>
#include<gui/file-manager.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/task-context.h>
#include<pkgd/package-events.h>

#define PORTAL_PATH "/system/portal"
/* The session whose display the dialogs are on, as WM_BUS_PATH is. */
#define PORTAL_SESSION "0"
#define PORTAL_QUEUE_MAX 16
#define PORTAL_CHOICES_MAX 4
#define PORTAL_TIMEOUT_MAX 120000
#define PORTAL_USER_GROUPS_MAX 32
#define PORTAL_URI_MAX 64U
#define PORTAL_URI_DOCUMENTS_PER_UID 32U
#define PORTAL_URI_GRANTS_PER_UID 16U
#define PORTAL_URI_TASK_MAX GUI_TASK_ID_MAX
#define PORTAL_URI_PACKAGE_MAX GUI_TASK_PACKAGE_MAX
#define PORTAL_URI_TOKEN_MAX GUI_FILE_CHOOSER_URI_MAX
#define PORTAL_URI_LIFETIME_MAX 120000U
#define PORTAL_URI_DEFAULT_LIFETIME 60000U
#define PORTAL_URI_ACCESS_READ 1U
#define PORTAL_URI_ACCESS_WRITE 2U

typedef struct portal_user_credential{
	uid_t uid;
	gid_t gid,groups[PORTAL_USER_GROUPS_MAX];
	size_t group_count;
	char name[65],home[GUI_FILE_CHOOSER_PATH_MAX];
}portal_user_credential;

typedef struct portal_request{
	char kind[32],title[129],body[1025],icon[97],requester[65];
	char choices[PORTAL_CHOICES_MAX][65];
	unsigned count,timeout;
	bool remember;
}portal_request;

#define PORTAL_ADB_PATH "/system/usb/adb"

typedef struct portal_item{
	portal_request request;
	ipcbus_call*call;
	uint64_t id,bus,deadline,adb_id;
	uid_t uid;
	pid_t pid;
	bool file_chooser,multiple;
	/* A package: it gets the chosen files and learns nothing else of the paths. */
	bool confined;
	/* The caller gets a descriptor to change the file with, for open and save. */
	bool writable;
	unsigned chooser_mode;
	int chooser_error;
	uint32_t adb_port;
	char filters[GUI_FILE_CHOOSER_FILTERS_MAX][GUI_FILE_CHOOSER_FILTER_NAME_MAX];
	size_t filter_count;
	portal_user_credential credential;
	char current_folder[GUI_FILE_CHOOSER_PATH_MAX],current_name[256];
	char key[1025];
	char package[PORTAL_URI_PACKAGE_MAX];
	char task[PORTAL_URI_TASK_MAX];
}portal_item;

typedef struct portal_uri_document{
	bool used;
	uint64_t id,owner_bus,expires;
	uid_t owner_uid;
	int fd;
	char uri[PORTAL_URI_TOKEN_MAX],package[PORTAL_URI_PACKAGE_MAX],task[PORTAL_URI_TASK_MAX];
}portal_uri_document;

typedef struct portal_uri_stream{
	uint64_t epoch,revision;
	bool dirty;
}portal_uri_stream;

typedef struct portal_uri_grant{
	bool used,revoked;
	uint64_t id,owner_bus,target_bus,expires;
	uid_t owner_uid,target_uid;
	uint32_t access;
	int fd;
	char uri[PORTAL_URI_TOKEN_MAX],package[PORTAL_URI_PACKAGE_MAX],task[PORTAL_URI_TASK_MAX];
	char owner_package[PORTAL_URI_PACKAGE_MAX],owner_task[PORTAL_URI_TASK_MAX];
}portal_uri_grant;

/*
 * The package a process was launched for, the display of its session, and
 * whether the package may ask for files to change.
 */
typedef int(*portal_app_session_fn)(int bus,pid_t pid,uid_t uid,
	char*id,size_t id_size,char*session,size_t session_size,bool*write);

typedef struct portal{
	int bus,backend,events;
	/* Asks pkgd when NULL; tests set it. */
	portal_app_session_fn app_session;
	uint64_t next_id,shown,last_tick;
	portal_item items[PORTAL_QUEUE_MAX];
	size_t count;
	aux_lv_window*window;
	void*chooser;
	void*remember;
	bool raise,adb_dirty,answer,remember_choice;
	unsigned choice;
	/* Notify's queue and the once keys already taken. */
	void*notices;
	const char*path;
	const gui_window_client_ops*ops;
	void*ops_opaque;
	uint64_t next_uri_id;
	int package_events,task_events;
	portal_uri_stream package_stream,task_stream;
	portal_uri_document documents[PORTAL_URI_MAX];
	portal_uri_grant grants[PORTAL_URI_MAX];
}portal;

extern uint64_t portal_now(void);
extern int portal_request_read(ipcbus_view value,portal_request*request);
extern void portal_request_write(ipcbus_writer*writer,const portal_request*request);
extern int portal_open(portal*service,const char*path);
extern void portal_close(portal*service);
extern int portal_step(portal*service,int timeout);
extern void portal_finish(portal*service,size_t index,unsigned choice,bool remember,const char*reason);
extern void portal_announce(portal*service,const portal_item*item,const char*state);
extern int portal_ui_show(portal*service);
struct lv_obj_t;
extern uint32_t portal_ui_dpi(const gui_window_caps*caps,shell_prefs*prefs);
extern void portal_ui_theme(struct lv_obj_t*screen,const shell_prefs*prefs);
extern void portal_ui_close(portal*service);
extern int portal_adb_refresh(portal*service);
extern int portal_adb_answer(portal*service,const portal_item*item,unsigned choice,bool remember);
extern int portal_adb_answer_to(portal*service,const portal_item*item,unsigned choice,bool remember,const char*backend);
extern int portal_adb_fingerprint(const char*key,char*text,size_t size);
extern int portal_adb_remember(const char*directory,const char*key);
extern int portal_adb_trust(int bus,const char*key,bool save);
extern int32_t portal_notify(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque);
extern void portal_notify_flush(portal*service);
extern int portal_credential_resolve_groups(uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,portal_user_credential*credential);
extern int portal_credential_open(const portal_user_credential*credential,
	const char*path,int flags,mode_t mode);
extern int portal_credential_openat(const portal_user_credential*credential,
	int dirfd,const char*name,int flags,mode_t mode);
/* Removes name only while it is the file of fd and has nothing in it, else ESTALE. */
extern int portal_credential_remove_unused(const portal_user_credential*credential,
	int dirfd,const char*name,int fd);
extern int portal_credential_save_path(const portal_user_credential*credential,
	const char*path,const void*data,size_t size,bool*committed);
extern int portal_credential_save_at(const portal_user_credential*credential,
	int dirfd,const char*name,const void*data,size_t size,bool*committed);
/* Test-only: fail the directory fsync after a successful rename. */
extern void portal_credential_save_test_fsync_dir(bool failed);
typedef struct portal_credential_test_caps{
	uint32_t effective[2],permitted[2],inheritable[2];
	bool no_new_privs;
	/*
	 * What a process of the user's own may do to the child: signal it, which
	 * the time limit bounds, but neither trace it nor open its memory.
	 */
	bool user_may_signal,user_may_trace,dumpable;
}portal_credential_test_caps;
/* Test-only: report the hardened child's capability state. */
extern int portal_credential_test_state(const portal_user_credential*credential,
	portal_credential_test_caps*state);
/* Test-only: a child which stops for good, waited for that long. */
extern int portal_credential_test_stall(const portal_user_credential*credential,int timeout_ms);
/* Under the directories that hold the user's files, and without "." or "..". */
extern bool portal_path_allowed(const char*path,size_t length);
#define PORTAL_PATH_LABEL_MAX 2048U
/*
 * A path as the user is shown it. What does not print or changes the order of the
 * text is written out, a long directory loses its middle and the name is whole.
 * Either part may be NULL.
 */
extern void portal_path_label(const char*directory,const char*name,char label[PORTAL_PATH_LABEL_MAX]);
extern int portal_chooser_show(portal*s);
extern void portal_chooser_close(portal*s);
extern int portal_chooser_reply(portal*s,portal_item*item,bool accepted);
extern int portal_uri_document_add(portal*s,uint64_t owner_bus,uid_t owner_uid,
	const char*package,const char*task,int fd,char*uri,size_t uri_size);
extern void portal_uri_document_discard(portal*s,const char*uri);
extern void portal_uri_close(portal*s);
extern void portal_uri_expire(portal*s,uint64_t now);
extern void portal_uri_package_event(int bus,int handle,const ipcbus_message*msg,void*opaque);
extern void portal_uri_task_event(int bus,int handle,const ipcbus_message*msg,void*opaque);
extern int portal_uri_grant_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque);
extern int portal_uri_open_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque);
extern int portal_uri_revoke_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque);
extern int portal_uri_finish_task_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque);
int portal_filter_preflight(const char*text);
#endif
