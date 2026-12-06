#ifndef _KERNEL_DEVICE_GROUPS_H
#define _KERNEL_DEVICE_GROUPS_H

/* Device gids are reserved here and generate the kifs group entries.
 * disk keeps Debian's gid 6; input and fastrpc use 998 and 997, above
 * the existing service gids 991-993, since no local convention exists.
 */
#define DEVICE_GID_DISK 6
#define DEVICE_GID_FASTRPC 997
#define DEVICE_GID_INPUT 998

#define DEVICE_GROUP_STRING_INNER(value) #value
#define DEVICE_GROUP_STRING(value) DEVICE_GROUP_STRING_INNER(value)

#endif
