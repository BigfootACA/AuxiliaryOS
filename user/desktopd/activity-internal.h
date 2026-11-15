/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_ACTIVITY_INTERNAL_H
#define AUXILIARYOS_DESKTOP_ACTIVITY_INTERNAL_H

#include<gui/intent.h>
#include<ipcbus.h>
#include<sys/types.h>

#define DESKTOP_IDENTITY_PERMISSION_MAX 64U
#define DESKTOP_IDENTITY_URI_GRANT_MAX 16U

typedef struct gui_intent_caller gui_intent_caller;
typedef struct gui_intent_candidate gui_intent_candidate;
typedef struct gui_activity_launch gui_activity_launch;

/* What pkgd vouches for after desktopd gives it the sender's runtime uid. */
struct desktop_activity_identity{
	char package[GUI_INTENT_ID_MAX];
	char permissions[DESKTOP_IDENTITY_PERMISSION_MAX][GUI_INTENT_PERMISSION_MAX];
	size_t permission_count;
	char uri_grants[DESKTOP_IDENTITY_URI_GRANT_MAX][GUI_INTENT_URI_MAX];
	size_t uri_grant_count;
};

struct gui_intent_caller{
	uid_t uid;
	uint32_t user;
	uint64_t catalog_revision;
	bool background;
	bool user_interaction;
	struct desktop_activity_identity auth;
};

struct gui_intent_candidate{
	char component[GUI_INTENT_COMPONENT_MAX];
	char package[GUI_INTENT_ID_MAX];
	char activity[GUI_INTENT_ID_MAX];
	char permission[GUI_INTENT_PERMISSION_MAX];
	char launch_mode[32];
	uint32_t user;
	unsigned instance_limit;
	uint64_t generation;
};

struct gui_activity_launch{
	uint64_t operation;
	uint64_t task;
	uint64_t generation;
	char result[16];
	char component[GUI_INTENT_COMPONENT_MAX];
	int error;
	size_t candidate_count;
};

typedef struct gui_activity_session gui_activity_session;

typedef int(*gui_intent_policy)(
	void*opaque,const gui_activity_record*activity,
	const gui_intent*intent,const gui_intent_caller*caller
);

extern size_t gui_intent_encoded_size(const gui_intent*intent);
extern int gui_intent_resolve(
	const gui_activity_catalog*catalog,const gui_intent_caller*caller,
	const gui_intent*intent,gui_intent_policy policy,void*policy_opaque,
	gui_intent_candidate*candidates,size_t capacity,size_t*count
);
extern int gui_intent_match_for_default(
	const gui_activity_catalog*catalog,uint32_t user,const gui_intent*intent,
	gui_intent_candidate*candidates,size_t capacity,size_t*count
);

extern gui_activity_session*desktop_activity_session_create(void);
extern void desktop_activity_session_destroy(gui_activity_session*session);
extern void desktop_activity_set_policy(
	gui_activity_session*session,gui_intent_policy policy,void*opaque
);
extern int desktop_set_intent_default(
	gui_activity_session*session,const gui_activity_catalog*catalog,
	uint32_t user,const char*action,const char*mime,const char*scheme,
	const char*component
);
extern int desktop_clear_intent_default(
	gui_activity_session*session,uint32_t user,const char*action,
	const char*mime,const char*scheme
);
extern int desktop_start_activity(
	gui_activity_catalog*catalog,gui_activity_session*session,
	const gui_intent_caller*caller,const gui_intent*intent,
	bool new_instance,uint64_t task_hint,
	gui_intent_candidate*candidates,size_t capacity,gui_activity_launch*out
);
extern int desktop_activity_task_read(
	const gui_activity_session*session,uint64_t id,uint32_t*user,
	char*owner,size_t owner_size,char*component,size_t component_size
);

typedef int(*desktop_activity_identity_cb)(
	void*opaque,uid_t uid,uint32_t user,struct desktop_activity_identity*identity
);

typedef int(*desktop_activity_state_cb)(
	void*opaque,pid_t tgid,bool*background,bool*user_interaction
);

extern int desktop_activity_pkgd_identity(
	void*opaque,uid_t uid,uint32_t user,struct desktop_activity_identity*identity
);

typedef struct desktop_activity_wm_property{
	uint8_t*data;
	size_t size;
}desktop_activity_wm_property;

typedef struct desktop_activity_wm_cache{
	int bus;
	int activity_watch;
	int scene_watch;
	bool resubscribe;
	desktop_activity_wm_property activity;
	desktop_activity_wm_property scene;
}desktop_activity_wm_cache;

#define DESKTOP_ACTIVITY_WM_CACHE 1
extern int desktop_activity_wm_cache_open(desktop_activity_wm_cache*cache,int bus);
extern void desktop_activity_wm_cache_close(desktop_activity_wm_cache*cache);
extern int desktop_activity_wm_state(
	void*opaque,pid_t tgid,bool*background,bool*user_interaction
);

struct desktop_activity_bus{
	int method;
	gui_activity_catalog*catalog;
	gui_activity_session*session;
	desktop_activity_identity_cb identity;
	desktop_activity_state_cb state;
	void*opaque;
};

extern int desktop_activity_bus_open(
	struct desktop_activity_bus*activity,int bus,const char*path,
	gui_activity_catalog*catalog,gui_activity_session*session,
	desktop_activity_identity_cb identity,desktop_activity_state_cb state,void*opaque
);
extern void desktop_activity_bus_close(struct desktop_activity_bus*activity);

#endif
