/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef GUI_MOTION_H
#define GUI_MOTION_H

#include<stdbool.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

enum gui_motion_curve{
	GUI_MOTION_LINEAR,GUI_MOTION_STANDARD,GUI_MOTION_ENTER,
	GUI_MOTION_EXIT,GUI_MOTION_EMPHASIZED,
};
enum gui_motion_token{
	GUI_MOTION_FEEDBACK,GUI_MOTION_POPUP_IN,GUI_MOTION_POPUP_OUT,
	GUI_MOTION_ROW_CHANGE,GUI_MOTION_ROW_EXPAND,GUI_MOTION_PAGE_PUSH,
	GUI_MOTION_PAGE_POP,GUI_MOTION_APP_OPEN,GUI_MOTION_APP_CLOSE,
	GUI_MOTION_SWITCH,GUI_MOTION_PANEL_IN,GUI_MOTION_PANEL_OUT,
	GUI_MOTION_RECENTS_IN,GUI_MOTION_RECENTS_OUT,GUI_MOTION_SNAP,
	GUI_MOTION_ANCHOR_IN,GUI_MOTION_BOOT_MENU,GUI_MOTION_REVEAL,
	GUI_MOTION_TOKEN_COUNT
};
enum gui_motion_mode{GUI_MOTION_OFF,GUI_MOTION_REDUCED,GUI_MOTION_FULL};
struct gui_motion_spec{
	enum gui_motion_curve curve;
	/* Limits for optional short translation and floating-window scale. */
	unsigned ms,offset_dp,min_scale_percent;
	bool local_fade;
};
struct ipcbus_value;
/* Pass the bound window's committed Configuration, or NULL after loss. */
extern enum gui_motion_mode gui_motion_policy(const struct ipcbus_value*configuration);
extern const struct gui_motion_spec*gui_motion_spec(enum gui_motion_token token);
extern bool gui_motion_sample(enum gui_motion_curve curve,int32_t from,int32_t to,
	uint64_t elapsed_ns,uint64_t duration_ns,int32_t*value);

enum gui_motion_source{GUI_MOTION_NO_SOURCE,GUI_MOTION_VBLANK,GUI_MOTION_TE,GUI_MOTION_SOFTWARE};
struct gui_motion_frame{
	uint64_t output,generation,sequence,frame_time_ns,interval_ns,target_ns,deadline_ns;
	enum gui_motion_source source;
	bool timing_valid,connected;
	int error;
};
/* The Choreographer adapter validates event_seq,clock and the pending cookie
 * before passing a frame here; those transport fields are not timeline state. */
struct gui_motion_key{
	uint64_t owner,life,group,scene;
};
struct gui_motion_action{
	struct gui_motion_key key;
	enum gui_motion_token token;
	/* One scalar can drive all properties of this owner/effect group together. */
	int32_t from,to; /* Full path endpoints, even when reversing. */
	/* A release can supply the full path length when from is the drag position. */
	uint32_t settle_distance;
	bool local_opacity; /* Only a small, inexpensive opacity change. */
	bool interactive; /* Offer the latest direct input once, on a full-motion grant. */
};
enum gui_motion_event{
	GUI_MOTION_SAMPLE,GUI_MOTION_FINISHED,GUI_MOTION_CANCELLED,GUI_MOTION_SNAP_TO_END,
	GUI_MOTION_DIRECT,
};
struct gui_motion_ops{
	/* Post/cancel one scheduler callback; delivery is deferred to the UI loop. */
	void(*post)(void*ctx,uint64_t cookie);
	void(*cancel)(void*ctx,uint64_t cookie);
	bool(*live)(void*ctx,uint64_t owner,uint64_t life); /* Side-effect-free lookup. */
	/* SNAP updates the model without an animation grant; FINISHED was already presented. */
	void(*notify)(void*owner_ctx,struct gui_motion_key key,uint64_t track,enum gui_motion_event event,
		int32_t value,const struct gui_motion_frame*frame);
};
typedef struct gui_motion_timeline gui_motion_timeline;
/* One UI thread and one output clock session. Detach the provider before destroying. */
extern gui_motion_timeline*gui_motion_create(uint64_t output,uint64_t generation,
	const struct gui_motion_ops*ops,void*ctx);
extern void gui_motion_destroy(gui_motion_timeline*t);
/* Returns a fresh life or zero on failure. On success release runs after the last callback. */
extern uint64_t gui_motion_bind(gui_motion_timeline*t,uint64_t owner,void*owner_ctx,void(*release)(void*));
extern void gui_motion_set_mode(gui_motion_timeline*t,enum gui_motion_mode mode);
extern int gui_motion_start(gui_motion_timeline*t,const struct gui_motion_action*action);
extern void gui_motion_cancel(gui_motion_timeline*t,struct gui_motion_key key);
/* Revoke before freeing/hiding the owner. Teardown does not notify it. */
extern void gui_motion_forget(gui_motion_timeline*t,uint64_t owner,uint64_t life);
/* A matching disconnected/error grant ends this clock session; rebind on recovery. */
extern void gui_motion_grant(gui_motion_timeline*t,uint64_t cookie,const struct gui_motion_frame*frame);
/* An expired, otherwise valid grant is consumed without sampling or advancing time. */
extern void gui_motion_grant_at(
	gui_motion_timeline*t,uint64_t cookie,const struct gui_motion_frame*frame,uint64_t received_ns
);
extern uint64_t gui_motion_cookie(const gui_motion_timeline*t);
/* Acknowledge each sample after submitting the frame batch; a rejected sample is never visible. */
extern void gui_motion_presented(gui_motion_timeline*t,uint64_t life,uint64_t track,uint64_t sequence,bool accepted);

#ifdef __cplusplus
}
#endif
#endif
