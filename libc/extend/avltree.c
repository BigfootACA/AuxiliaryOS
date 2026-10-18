/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<avltree.h>
#include<stddef.h>

static unsigned height(const avl_node*node){
	return node?node->height:0;
}

static void update(avl_node*node){
	unsigned left=height(node->left),right=height(node->right);
	node->height=1+(left>right?left:right);
}

static void replace(avl_root*root,avl_node*node,avl_node*next){
	if(!node->parent)root->node=next;
	else if(node->parent->left==node)node->parent->left=next;
	else node->parent->right=next;
	if(next)next->parent=node->parent;
}

static avl_node*rotate_left(avl_root*root,avl_node*node){
	avl_node*next=node->right;
	replace(root,node,next);
	node->right=next->left;
	if(node->right)node->right->parent=node;
	next->left=node;
	node->parent=next;
	update(node);
	update(next);
	return next;
}

static avl_node*rotate_right(avl_root*root,avl_node*node){
	avl_node*next=node->left;
	replace(root,node,next);
	node->left=next->right;
	if(node->left)node->left->parent=node;
	next->right=node;
	node->parent=next;
	update(node);
	update(next);
	return next;
}

static void rebalance(avl_root*root,avl_node*node){
	while(node){
		update(node);
		int difference=(int)height(node->left)-(int)height(node->right);
		if(difference>1){
			if(height(node->left->left)<height(node->left->right))rotate_left(root,node->left);
			node=rotate_right(root,node);
		}else if(difference<-1){
			if(height(node->right->right)<height(node->right->left))rotate_right(root,node->right);
			node=rotate_left(root,node);
		}
		node=node->parent;
	}
}

void avl_insert(avl_root*root,avl_node*node,avl_node*parent,avl_node**link){
	*node=(avl_node){.parent=parent,.height=1};
	*link=node;
	rebalance(root,parent);
}

void avl_erase(avl_root*root,avl_node*node){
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
	rebalance(root,parent);
}
