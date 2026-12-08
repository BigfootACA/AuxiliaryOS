/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_APP_PRINCIPAL_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_APP_PRINCIPAL_H

#include<stdint.h>

/*
 * Turns the calling root child into the session app principal: of the
 * supplementary groups only the desktop entry groups in groups, no role,
 * NO_NEW_PRIVS, and of the capabilities only those in granted. Capabilities
 * remain non-ambient, so an app must explicitly delegate one to a child.
 * Returns -1 with errno on failure.
 */
extern int desktop_shell_app_principal(uint64_t granted,uint32_t groups);

#endif
