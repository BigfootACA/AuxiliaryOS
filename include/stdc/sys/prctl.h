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
#define PR_GET_SECCOMP         21
#define PR_SET_SECCOMP         22
#define PR_CAPBSET_READ 23
#define PR_CAPBSET_DROP 24
#define PR_SET_SECUREBITS 28
#define PR_GET_SECUREBITS 27
#define PR_SET_CHILD_SUBREAPER 36
#define PR_GET_CHILD_SUBREAPER 37
#define PR_SET_NO_NEW_PRIVS    38
#define PR_GET_NO_NEW_PRIVS    39
#define PR_AUX_SET_EXEC_ROLE   0x415801
#define PR_AUX_SET_APP_IDENTITY 0x415802
#define PR_AUX_GRANT_ADMIN     1
#define PR_AUX_GRANT_ACCESSIBILITY 2
#define PR_AUX_GRANT_APP_EVENTS 4
#define AUX_ROLE_NONE          0
#define AUX_ROLE_SERVICE       1
#define AUX_ROLE_ADMIN         2
#define AUX_ROLE_MANAGER       3
#define AUX_ROLE_ACCESSIBILITY 4
#define PR_CAP_AMBIENT         47
#define PR_CAP_AMBIENT_IS_SET  1
#define PR_CAP_AMBIENT_RAISE   2
#define PR_CAP_AMBIENT_LOWER   3
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#define PR_SVE_SET_VL          50
#define PR_SVE_GET_VL          51

#define SECBIT_NOROOT (1U << 0)
#define SECBIT_NOROOT_LOCKED (1U << 1)
#define SECBIT_NO_SETUID_FIXUP (1U << 2)
#define SECBIT_NO_SETUID_FIXUP_LOCKED (1U << 3)
#define SECBIT_KEEP_CAPS (1U << 4)
#define SECBIT_KEEP_CAPS_LOCKED (1U << 5)
#define SECBIT_NO_CAP_AMBIENT_RAISE (1U << 6)
#define SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED (1U << 7)

#ifdef USER
extern int prctl(int option,...);

/*
 * The exec role of a shell a service opens for the user it just became:
 * root gets admin when the service holds the admin grant, anyone else, and
 * root without the grant, gets none. 0 or -1 with errno.
 */
static inline int aux_exec_role_for_user(unsigned uid){
	if(!uid&&!prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0))return 0;
	return prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0);
}
#endif

#endif
