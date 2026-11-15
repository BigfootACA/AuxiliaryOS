/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The accounts the system has of its own. The kernel writes the passwd
 * and group files that name them, and the files and devices that belong
 * to the services are theirs because of these numbers.
 */

#ifndef _KERNEL_FS_ACCOUNTS_H
#define _KERNEL_FS_ACCOUNTS_H

/* The storage service: it runs as this account, and owns what it manages. */
#define AUX_ACCOUNT_STORAGED_UID 995
#define AUX_GROUP_STORAGED_GID 1015

/* The group that owns the installed ADB keys. */
#define AUX_GROUP_ADB_GID 999

/* The group of the accounts that may manage the volumes of the system. */
#define AUX_GROUP_STORAGE_GID 1000

#endif
