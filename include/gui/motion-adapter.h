/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_GUI_MOTION_ADAPTER_H
#define AUXILIARYOS_GUI_MOTION_ADAPTER_H

#include<gui/motion.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_motion_adapter gui_motion_adapter;
struct gui_motion_adapter_ops{
	/* A bound provider supplies request, cancel_request and close_clock together. */
	void(*request)(void*ctx,uint64_t cookie);
	void(*cancel_request)(void*ctx,uint64_t cookie);
	bool(*live)(void*ctx,uint64_t owner,uint64_t life);
	void(*apply)(void*ctx,uint64_t owner,int32_t value,enum gui_motion_event event);
	void(*close_clock)(void*ctx);
};

/* A clockless adapter follows direct input and settles timed actions immediately. */
extern gui_motion_adapter*gui_motion_adapter_create(
	uint64_t output,uint64_t generation,const struct gui_motion_adapter_ops*ops,void*ctx
);
/* Like other adapter calls, use on the UI thread. May be called from apply. */
extern void gui_motion_adapter_destroy(gui_motion_adapter*adapter);
extern uint64_t gui_motion_adapter_bind(
	gui_motion_adapter*adapter,uint64_t owner
);
extern void gui_motion_adapter_forget(
	gui_motion_adapter*adapter,uint64_t owner,uint64_t life
);
extern void gui_motion_adapter_set_mode(
	gui_motion_adapter*adapter,enum gui_motion_mode mode
);
extern int gui_motion_adapter_start(
	gui_motion_adapter*adapter,const struct gui_motion_action*action
);
extern int gui_motion_adapter_follow(
	gui_motion_adapter*adapter,struct gui_motion_key key,int32_t visible,int32_t value
);
extern void gui_motion_adapter_cancel(
	gui_motion_adapter*adapter,struct gui_motion_key key
);
extern void gui_motion_adapter_grant(
	gui_motion_adapter*adapter,uint64_t cookie,const struct gui_motion_frame*frame,uint64_t received_ns
);
/* Release the provider permanently (including a request timeout with no Frame reply). */
extern void gui_motion_adapter_lost(gui_motion_adapter*adapter);
/* Call after submitting the batch. A stale sequence never acknowledges a newer batch. */
extern void gui_motion_adapter_presented(gui_motion_adapter*adapter,uint64_t sequence,bool accepted);
extern uint64_t gui_motion_adapter_cookie(const gui_motion_adapter*adapter);
extern unsigned gui_motion_adapter_pending(const gui_motion_adapter*adapter);

#ifdef __cplusplus
}
#endif
#endif
