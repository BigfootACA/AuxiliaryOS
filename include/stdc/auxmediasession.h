/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUXMEDIASESSION_H
#define _AUXMEDIASESSION_H

#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define AUX_MEDIASESSION_PATH "/system/media/sessions"
#define AUX_MEDIASESSION_PATH_MAX 192U
#define AUX_MEDIASESSION_AUDIO_MAX 192U
#define AUX_MEDIASESSION_TITLE_MAX 128U

#define AUX_MEDIASESSION_ACTION_PLAY (1U<<0)
#define AUX_MEDIASESSION_ACTION_PAUSE (1U<<1)
#define AUX_MEDIASESSION_ACTION_STOP (1U<<2)
#define AUX_MEDIASESSION_ACTION_NEXT (1U<<3)
#define AUX_MEDIASESSION_ACTION_PREVIOUS (1U<<4)
#define AUX_MEDIASESSION_ACTION_ALL (UINT32_C(0x1f))

typedef enum aux_mediasession_state{
	AUX_MEDIASESSION_STATE_UNKNOWN=0,
	AUX_MEDIASESSION_STATE_PLAYING,
	AUX_MEDIASESSION_STATE_PAUSED,
	AUX_MEDIASESSION_STATE_STOPPED,
}aux_mediasession_state;

typedef struct aux_mediasession_info{
	char title[AUX_MEDIASESSION_TITLE_MAX+1U];
	uint32_t state;
	uint32_t actions;
}aux_mediasession_info;

typedef struct aux_mediasession{
	bool active;
	uint64_t id;
	int lease;
	char path[AUX_MEDIASESSION_PATH_MAX];
}aux_mediasession;

typedef struct aux_mediasession_current{
	bool present;
	uint64_t id;
	char path[AUX_MEDIASESSION_PATH_MAX];
	aux_mediasession_info info;
}aux_mediasession_current;

extern void aux_mediasession_info_init(aux_mediasession_info*info,
	const char*title,uint32_t state,uint32_t actions);
/*
 * Opens a session on bus for its owner, bound to the audiod stream whose
 * Focus property decides whether it may receive media keys. The lease keeps
 * it alive: closing lease, or aux_mediasession_disconnect, removes it
 * without a Close call. The lease carries no data: the service watches it
 * only for close, so writing to it does not refresh the session.
 */
extern int aux_mediasession_open(int bus,const char*audio,
	const aux_mediasession_info*info,aux_mediasession*session);
extern int aux_mediasession_update(int bus,aux_mediasession*session,
	const aux_mediasession_info*info);
extern int aux_mediasession_close(int bus,aux_mediasession*session);
extern void aux_mediasession_disconnect(aux_mediasession*session);
/*
 * The focused session, absent when none is: the state lockscreens and
 * desktops read. SetFocus is privileged and changes it explicitly.
 */
extern int aux_mediasession_current_get(int bus,aux_mediasession_current*current);
extern int aux_mediasession_set_focus(int bus,const char*path);
/* One AUX_MEDIASESSION_ACTION_* action, sent to the owner as an event. */
extern int aux_mediasession_control(int bus,const char*path,uint32_t action);
extern int aux_mediasession_watch_events(int bus,const char*path,
	ipcbus_event_cb callback,void*userdata);

#endif
