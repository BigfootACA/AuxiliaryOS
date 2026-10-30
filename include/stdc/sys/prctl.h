/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_PRCTL_H
#define _SYS_PRCTL_H

#define PR_SET_PDEATHSIG        1
#define PR_GET_PDEATHSIG        2
#define PR_GET_DUMPABLE         3
#define PR_SET_DUMPABLE         4
#define PR_SET_KEEPCAPS         8
#define PR_GET_KEEPCAPS         9
#define PR_SET_NAME            15
#define PR_GET_NAME            16
#define PR_SET_CHILD_SUBREAPER 36
#define PR_GET_CHILD_SUBREAPER 37
#define PR_SET_NO_NEW_PRIVS    38
#define PR_GET_NO_NEW_PRIVS    39
#define PR_SVE_SET_VL          50
#define PR_SVE_GET_VL          51

#ifdef USER
extern int prctl(int option,...);
#endif

#endif
