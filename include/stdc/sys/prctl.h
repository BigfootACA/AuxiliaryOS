/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_PRCTL_H
#define _SYS_PRCTL_H

#define PR_SET_PDEATHSIG        1
#define PR_GET_PDEATHSIG        2
#define PR_GET_DUMPABLE         3
#define PR_SET_DUMPABLE         4
#define PR_SET_KEEPCAPS         8
#define PR_GET_KEEPCAPS         7
#define PR_SET_NAME            15
#define PR_GET_NAME            16
#define PR_SET_CHILD_SUBREAPER 36
#define PR_GET_CHILD_SUBREAPER 37
#define PR_SET_NO_NEW_PRIVS    38
#define PR_GET_NO_NEW_PRIVS    39
#define PR_AUX_SET_EXEC_ROLE   0x415801
#define PR_AUX_GRANT_ADMIN     1
#define AUX_ROLE_NONE          0
#define AUX_ROLE_SERVICE       1
#define AUX_ROLE_ADMIN         2
#define AUX_ROLE_MANAGER       3
#define PR_CAP_AMBIENT         47
#define PR_CAP_AMBIENT_IS_SET  1
#define PR_CAP_AMBIENT_RAISE   2
#define PR_CAP_AMBIENT_LOWER   3
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#define PR_SVE_SET_VL          50
#define PR_SVE_GET_VL          51

#ifdef USER
extern int prctl(int option,...);
#endif

#endif
