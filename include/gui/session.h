/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SESSION_H
#define AUXILIARYOS_GUI_SESSION_H

/*
 * The desktop session, on IPCBUS at GUI_SESSION_PATH:
 *
 *   Logout                     ends the session: its programs are stopped
 *   Continue                   the boot menu chose the desktop: shells
 *                              start while it stays on the screen
 *   Shown                      a shell is on the screen
 *   RegisterWindow             {window,handle,display,workspace,capability}
 *                              -> placement; registration belongs to the bus
 *   UnregisterWindow           {window,capability} (the registering bus only)
 *   MoveWindowPrepare         {window,display,workspace,rect,revision,
 *                              capability} -> operation path
 *   MoveWindowCommit           {token,capability} -> placement
 *   MoveWindowAbort            {token,capability}
 *   MoveWindowStatus           {token,capability} -> operation status
 *   SetWorkspace               {display,workspace,revision?} -> revision
 *
 *   Topology                   {revision,displays[]} property
 *   Windows                    {revision,windows[]} property
 *   desktop-session            is the channel carrying lifecycle events;
 *                              operation objects expose Status, Revision,
 *                              Error and Owner until they expire.
 *
 *   LaunchApp {display, app}   a registered app, launched by the session
 *   DesktopShown               a property, 1 once a shell said Shown: the
 *                              boot menu waiting for it may go
 */

#include<ipcbus.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_SESSION_PATH "/desktop/session"

/* Ask the session to end: 0, or -1 and errno. */
extern int gui_session_logout(void);
/* The boot menu chose the desktop and stays up meanwhile: 0, or -1 and errno, ENOENT outside a session. */
extern int gui_session_continue(void);
/* Say a shell is on the screen: 0, or -1 and errno. */
extern int gui_session_shown(void);
/* Ask the session to launch a registered application on display. */
extern int gui_session_launch_app(const char*display,const char*app);
/* Hear DesktopShown change on the process's bus: the watch's handle, or -1 and errno. */
extern int gui_session_watch_shown(ipcbus_event_cb callback,void*userdata);

typedef struct gui_session_window_registration{
	uint32_t window;
	uint32_t handle;
	uint32_t display;
	uint32_t workspace;
	uint64_t capability;
	uint64_t revision;
}gui_session_window_registration;

typedef struct gui_session_rect{
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
}gui_session_rect;

typedef struct gui_session_operation_status{
	uint64_t token;
	uint64_t revision;
	uint64_t owner;
	int32_t error;
	uint32_t status;
}gui_session_operation_status;

extern int gui_session_register_window(
	gui_session_window_registration*registration
);
extern int gui_session_unregister_window(uint32_t window,uint64_t capability);
extern int gui_session_move_window_prepare(
	uint32_t window,uint32_t display,uint32_t workspace,
	const gui_session_rect*rect,uint64_t revision,uint64_t capability,
	gui_session_operation_status*operation
);
extern int gui_session_move_window_commit(
	const gui_session_operation_status*operation,uint64_t capability
);
extern int gui_session_move_window_abort(
	const gui_session_operation_status*operation,uint64_t capability
);
extern int gui_session_move_window_status(
	const gui_session_operation_status*operation,uint64_t capability,
	gui_session_operation_status*status
);
extern int gui_session_watch_topology(ipcbus_event_cb callback,void*userdata);
extern int gui_session_watch_windows(ipcbus_event_cb callback,void*userdata);

#ifdef __cplusplus
}
#endif
#endif
