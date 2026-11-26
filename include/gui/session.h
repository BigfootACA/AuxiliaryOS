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
 *   RegisterWindow             {window,display,workspace} -> placement;
 *                              registration belongs to the caller tgid
 *   UnregisterWindow           {window} (the registering tgid only)
 *   MoveWindowPrepare         {window,display,workspace,revision} -> token
 *   MoveWindowCommit           {token} -> placement (the registering tgid only)
 *   MoveWindowAbort            {token} (the registering tgid only)
 *   SetWorkspace               {display,workspace,revision?} -> revision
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
/* Hear DesktopShown change on the process's bus: the watch's handle, or -1 and errno. */
extern int gui_session_watch_shown(ipcbus_event_cb callback,void*userdata);

#ifdef __cplusplus
}
#endif
#endif
