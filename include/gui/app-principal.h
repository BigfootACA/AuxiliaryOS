/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_GUI_APP_PRINCIPAL_H
#define AUXILIARYOS_GUI_APP_PRINCIPAL_H

#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>

/* The user and group of the apps in the desktop session. */
extern void gui_session_app_ids(uid_t*uid,gid_t*gid);
extern bool gui_session_app_uid(uid_t uid);
/*
 * Turns the calling root child of a service into the session app principal: an
 * app identity of its own, which keeps the other apps of that user from tracing
 * or signalling it; of the supplementary groups only the desktop entry groups in
 * groups; no role, NO_NEW_PRIVS, and of the capabilities only those in granted.
 * Those are ambient for one exec. Returns -1 with errno on failure.
 */
extern int gui_session_app_principal(uint64_t granted,uint32_t groups);

#endif
