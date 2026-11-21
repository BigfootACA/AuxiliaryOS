/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_HASHTREE_H
#define AUXINSTALL_HASHTREE_H

#include <auxinstall/manifest.h>

#define AUX_INSTALL_HASHTREE_MAGIC "AUXHTREE1"
#define AUX_INSTALL_HASHTREE_HEADER_SIZE 25U
#define AUX_INSTALL_HASHTREE_LEAF_SIZE 1048576U
#define AUX_INSTALL_HASHTREE_MAX_SIZE (16U * 1024U * 1024U)

struct aux_install_hashtree {
	const uint8_t *leaves;
	uint64_t plain_size;
	uint32_t leaf_count;
};

int aux_install_hashtree_size(uint64_t plain_size, uint64_t *file_size);

/* On success, the tree borrows the immutable, verified hash list. */
int aux_install_hashtree_open(const void *data, size_t size, uint64_t plain_size,
	const struct aux_install_hashtree_ref *expected, struct aux_install_hashtree *tree);
int aux_install_hashtree_leaf_verify(const struct aux_install_hashtree *tree, uint32_t index,
	const void *data, size_t size);

#endif
