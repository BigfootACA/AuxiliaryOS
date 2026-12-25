/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_POSIX_TREE_H
#define AUXILIARYOS_USER_FILE_MANAGER_POSIX_TREE_H

extern int file_manager_posix_tree_copy(const char*source,const char*destination);
/* Copies, then removes from source what was copied and is unchanged. */
extern int file_manager_posix_tree_move(const char*source,const char*destination);
extern int file_manager_posix_tree_remove(const char*path);

#endif
