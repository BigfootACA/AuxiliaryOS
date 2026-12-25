/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_POSIX_TREE_H
#define AUXILIARYOS_USER_FILE_MANAGER_POSIX_TREE_H

#include<stdbool.h>

/* Asked between steps of a copy; true ends it with ECANCELED and nothing copied. */
typedef bool(*file_manager_posix_copy_cancel_fn)(void*opaque);

extern int file_manager_posix_tree_copy(const char*source,const char*destination);
extern int file_manager_posix_tree_copy_cancelable(
	const char*source,const char*destination,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
);
/* Copies, then removes from source what was copied and is unchanged. */
extern int file_manager_posix_tree_move(const char*source,const char*destination);
/* Also has the copy on the disk before anything goes, and cannot be cancelled after that. */
extern int file_manager_posix_tree_move_cancelable(
	const char*source,const char*destination,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
);
extern int file_manager_posix_tree_remove(const char*path);

#endif
