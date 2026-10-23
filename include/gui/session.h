/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SESSION_H
#define AUXILIARYOS_GUI_SESSION_H

/*
 * The desktop session, on IPCBUS at GUI_SESSION_PATH:
 *
 *   Logout                     ends the session: its programs are stopped
 *   PrefsSaved                 a property: a counter whoever saves the
 *                              preferences moves on, which every program
 *                              watching it hears, to read them again
 *   Continue                   the boot menu chose the desktop: shells
 *                              start while it stays on the screen
 *   Shown                      a shell is on the screen
 *   DesktopShown               a property, 1 once a shell said Shown: the
 *                              boot menu waiting for it may go
 *
 * The preferences themselves stay in their file, which holds the lock PIN's
 * hash: the property says only that they changed.
 */

#include<ipcbus.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_SESSION_PATH "/desktop/session"

/* Tell every program the saved preferences changed: 0, or -1 and errno, ENOENT outside a session. */
extern int gui_session_prefs_saved(void);
/*
 * Hear when they change, and when the session comes or goes, on the
 * process's bus: the watch's handle, or -1 and errno.
 */
extern int gui_session_watch_prefs(ipcbus_event_cb callback,void*userdata);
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
