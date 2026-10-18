/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "avltree-test"
#include<avltree.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define TREE_ITEMS 512U

typedef struct tree_item{
	avl_node node;
	unsigned key;
}tree_item;

typedef struct tree_validation{
	tree_item*items;
	const bool*present;
	bool visited[TREE_ITEMS];
	bool valid;
	bool have_previous;
	unsigned previous;
	unsigned count;
}tree_validation;

typedef enum tree_pattern{
	TREE_ASCENDING,
	TREE_DESCENDING,
	TREE_PERMUTED,
	TREE_PATTERNS,
}tree_pattern;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static unsigned validate_node(tree_validation*state,avl_node*node,avl_node*parent,unsigned depth){
	if(!node)return 0;
	uintn_t offset=(uintn_t)node-(uintn_t)state->items;
	if(depth>32||offset>=TREE_ITEMS*sizeof(*state->items)||offset%sizeof(*state->items)){
		state->valid=false;
		return 0;
	}
	unsigned index=offset/sizeof(*state->items);
	if(state->visited[index]){
		state->valid=false;
		return 0;
	}
	state->visited[index]=true;
	tree_item*item=state->items+index;
	state->valid&=node->parent==parent&&item->key==index&&state->present[index];
	unsigned left=validate_node(state,node->left,node,depth+1);
	if(state->have_previous&&state->previous>=item->key)state->valid=false;
	state->previous=item->key;
	state->have_previous=true;
	state->count++;
	unsigned right=validate_node(state,node->right,node,depth+1);
	unsigned height=1+MAX(left,right);
	state->valid&=node->height==height&&left<=right+1&&right<=left+1;
	return height;
}

static bool valid(avl_root*root,tree_item*items,const bool*present){
	tree_validation state={.items=items,.present=present,.valid=true};
	(void)validate_node(&state,root->node,NULL,0);
	unsigned expected=0;
	for(unsigned i=0;i<TREE_ITEMS;i++){
		if(present[i])expected++;
		if(state.visited[i]!=present[i])state.valid=false;
	}
	return state.valid&&state.count==expected;
}

static void insert(avl_root*root,tree_item*item){
	avl_node**link=&root->node,*parent=NULL;
	while(*link){
		parent=*link;
		tree_item*current=container_of(parent,tree_item,node);
		link=item->key<current->key?&parent->left:&parent->right;
	}
	avl_insert(root,&item->node,parent,link);
}

static unsigned key_at(tree_pattern pattern,unsigned index){
	if(pattern==TREE_DESCENDING)return TREE_ITEMS-index-1;
	if(pattern==TREE_PERMUTED)return (index*251U)&(TREE_ITEMS-1U);
	return index;
}

static bool ordered_case(tree_item*items,tree_pattern pattern){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	for(unsigned i=0;i<TREE_ITEMS;i++){
		unsigned key=key_at(pattern,i);
		insert(&root,items+key);
		present[key]=true;
		if(!check(valid(&root,items,present),"insertion preserves order, parents, heights, membership and AVL balance"))return false;
	}
	for(unsigned i=0;i<TREE_ITEMS;i++){
		unsigned key=key_at(pattern,i);
		if(pattern==TREE_ASCENDING)key=container_of(root.node,tree_item,node)->key;
		avl_erase(&root,&items[key].node);
		present[key]=false;
		avl_node*node=&items[key].node;
		if(!check(!node->height&&!node->parent&&!node->left&&!node->right,"erase clears the original intrusive node for reuse"))return false;
		if(!check(valid(&root,items,present),"root and non-root deletion preserve every structural invariant"))return false;
	}
	return check(!root.node,"erasing the complete tree clears its root");
}

static void mixed_case(tree_item*items){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	uint32_t random=UINT32_C(0x93147b2d);
	for(unsigned iteration=0;iteration<8192;iteration++){
		random=random*UINT32_C(1664525)+UINT32_C(1013904223);
		unsigned key=(random>>16)&(TREE_ITEMS-1U);
		if(present[key])avl_erase(&root,&items[key].node);
		else insert(&root,items+key);
		present[key]=!present[key];
		if(!check(valid(&root,items,present),"mixed removal and node reuse agree with an independent membership oracle"))return;
	}
	for(unsigned key=0;key<TREE_ITEMS;key++)if(present[key])avl_erase(&root,&items[key].node);
	check(!root.node,"mixed-operation cleanup leaves no root or owned nodes");
}

static int avltree_selftest(void){
	passed=failed=0;
	tree_item*items=calloc(TREE_ITEMS,sizeof(*items));
	if(!items)return ENOMEM;
	for(unsigned i=0;i<TREE_ITEMS;i++)items[i].key=i;
	bool healthy=true;
	for(tree_pattern pattern=TREE_ASCENDING;pattern<TREE_PATTERNS&&healthy;pattern++)healthy=ordered_case(items,pattern);
	if(healthy)mixed_case(items);
	free(items);
	log_info("AVL tree self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(avltree,"avltree","intrusive AVL ordering, deletion and reuse",avltree_selftest,SELFTEST_DEFAULT);
