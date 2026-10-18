/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef STDC_AVLTREE_H
#define STDC_AVLTREE_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct avl_node avl_node;

struct avl_node{
	avl_node*left;
	avl_node*right;
	avl_node*parent;
	uint8_t height;
};

typedef struct avl_root{
	avl_node*node;
}avl_root;

/* The owner supplies ordering, storage and synchronization. Initially root
 * is zero and nodes are unlinked. link is an empty child slot of parent, or
 * &root->node for an empty tree. Erase requires membership in this root and
 * leaves the node cleared for reuse. Neither operation allocates or sleeps. */
extern void avl_insert(avl_root*root,avl_node*node,avl_node*parent,avl_node**link);
extern void avl_erase(avl_root*root,avl_node*node);

#ifdef __cplusplus
}
#endif

#endif
