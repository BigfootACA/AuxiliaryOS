/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<avltree.h>
#include<defines.h>
#include<stddef.h>

static unsigned height(const avl_node*node){
	return node?node->height:0;
}

/* Inlined with a constant augment, so that plain trees never test for it. */
static inline force_inline void update(avl_node*node,avl_update augment){
	unsigned left=height(node->left),right=height(node->right);
	node->height=1+(left>right?left:right);
	if(augment)augment(node);
}

static void replace(avl_root*root,avl_node*node,avl_node*next){
	if(!node->parent)root->node=next;
	else if(node->parent->left==node)node->parent->left=next;
	else node->parent->right=next;
	if(next)next->parent=node->parent;
}

static inline force_inline avl_node*rotate_left(avl_root*root,avl_node*node,avl_update augment){
	avl_node*next=node->right;
	replace(root,node,next);
	node->right=next->left;
	if(node->right)node->right->parent=node;
	next->left=node;
	node->parent=next;
	update(node,augment);
	update(next,augment);
	return next;
}

static inline force_inline avl_node*rotate_right(avl_root*root,avl_node*node,avl_update augment){
	avl_node*next=node->left;
	replace(root,node,next);
	node->left=next->right;
	if(node->left)node->left->parent=node;
	next->right=node;
	node->parent=next;
	update(node,augment);
	update(next,augment);
	return next;
}

static inline force_inline void rebalance(avl_root*root,avl_node*node,avl_update augment){
	while(node){
		update(node,augment);
		int difference=(int)height(node->left)-(int)height(node->right);
		if(difference>1){
			if(height(node->left->left)<height(node->left->right))rotate_left(root,node->left,augment);
			node=rotate_right(root,node,augment);
		}else if(difference<-1){
			if(height(node->right->right)<height(node->right->left))rotate_right(root,node->right,augment);
			node=rotate_left(root,node,augment);
		}
		node=node->parent;
	}
}

static inline force_inline void insert(avl_root*root,avl_node*node,avl_node*parent,avl_node**link,avl_update augment){
	*node=(avl_node){.parent=parent,.height=1};
	*link=node;
	if(augment)augment(node);
	rebalance(root,parent,augment);
}

static inline force_inline void erase(avl_root*root,avl_node*node,avl_update augment){
	avl_node*parent;
	if(!node->left||!node->right){
		parent=node->parent;
		replace(root,node,node->left?:node->right);
	}else{
		avl_node*next=node->right;
		while(next->left)next=next->left;
		if(next->parent==node)parent=next;
		else{
			parent=next->parent;
			replace(root,next,next->right);
			next->right=node->right;
			next->right->parent=next;
		}
		replace(root,node,next);
		next->left=node->left;
		next->left->parent=next;
		next->height=node->height;
	}
	*node=(avl_node){0};
	rebalance(root,parent,augment);
}

void avl_insert(avl_root*root,avl_node*node,avl_node*parent,avl_node**link){
	insert(root,node,parent,link,NULL);
}

void avl_erase(avl_root*root,avl_node*node){
	erase(root,node,NULL);
}

void avl_insert_augmented(avl_root*root,avl_node*node,avl_node*parent,avl_node**link,avl_update augment){
	insert(root,node,parent,link,augment);
}

void avl_erase_augmented(avl_root*root,avl_node*node,avl_update augment){
	erase(root,node,augment);
}
