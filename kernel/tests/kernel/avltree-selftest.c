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
	/* What an augmented tree keeps about the subtree of this item. */
	unsigned items,highest;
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

static unsigned int successor_case(avl_root*root,bool direct){
	for(avl_node*node=root->node;node;){
		tree_item*item=container_of(node,tree_item,node);

		if(node->left&&node->right){
			avl_node*successor=node->right;

			while(successor->left)successor=successor->left;
			if((successor==node->right)==direct)return item->key;
		}
		node=node->left?:node->right;
	}
	return UINT_MAX;
}

static void insert_updated(avl_root*root,tree_item*item,avl_update update){
	avl_node**link=&root->node,*parent=NULL;
	while(*link){
		parent=*link;
		tree_item*current=container_of(parent,tree_item,node);
		link=item->key<current->key?&parent->left:&parent->right;
	}
	if(update)avl_insert_augmented(root,&item->node,parent,link,update);
	else avl_insert(root,&item->node,parent,link);
}

static void insert(avl_root*root,tree_item*item){
	insert_updated(root,item,NULL);
}

/* In no order of the keys, so that the highest one moves about in the tree. */
static unsigned item_value(const tree_item*item){
	return item->key*UINT32_C(2654435761)>>16;
}

static void summarize(avl_node*node){
	tree_item*item=container_of(node,tree_item,node);
	avl_node*children[]={node->left,node->right};
	item->items=1;
	item->highest=item_value(item);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		tree_item*child=container_of(children[i],tree_item,node);
		item->items+=child->items;
		item->highest=MAX(item->highest,child->highest);
	}
}

/* Counts the subtree again without the help of what its nodes hold. */
static bool summary_valid(avl_node*node,unsigned*items,unsigned*highest){
	unsigned left=0,right=0,left_highest=0,right_highest=0;
	*items=*highest=0;
	if(!node)return true;
	tree_item*item=container_of(node,tree_item,node);
	bool good=summary_valid(node->left,&left,&left_highest);
	good&=summary_valid(node->right,&right,&right_highest);
	*items=1+left+right;
	*highest=MAX(item_value(item),MAX(left_highest,right_highest));
	return good&&item->items==*items&&item->highest==*highest;
}

static void augmented_case(tree_item*items){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	uint32_t random=UINT32_C(0x5b0c9e13);
	unsigned count,highest;
	for(unsigned iteration=0;iteration<8192;iteration++){
		random=random*UINT32_C(1664525)+UINT32_C(1013904223);
		unsigned key=(random>>16)&(TREE_ITEMS-1U);
		if(present[key])avl_erase_augmented(&root,&items[key].node,summarize);
		else insert_updated(&root,items+key,summarize);
		present[key]=!present[key];
		if(!check(valid(&root,items,present),"an augmented tree keeps every structural invariant"))return;
		if(!check(summary_valid(root.node,&count,&highest),"every node of an augmented tree sums up its own subtree"))return;
	}
	for(unsigned key=0;key<TREE_ITEMS;key++)if(present[key]){
		avl_erase_augmented(&root,&items[key].node,summarize);
		if(!check(summary_valid(root.node,&count,&highest),"emptying an augmented tree keeps its sums"))return;
	}
	check(!root.node,"augmented cleanup leaves no root");
}

static void set_node(avl_node*node,avl_node*parent,avl_node*left,
		     avl_node*right,unsigned int height){
	*node=(avl_node){.left=left,.right=right,.parent=parent,.height=height};
}

static bool node_is(avl_node*node,avl_node*parent,avl_node*left,
		    avl_node*right,unsigned int height){
	return node->parent==parent&&node->left==left&&node->right==right&&
		node->height==height;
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

static void successor_cases(tree_item*items){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	uint32_t random=UINT32_C(0xa53c19e7);
	bool direct_seen=false,nested_seen=false;

	for(unsigned int iteration=0;iteration<8192;iteration++){
		random=random*UINT32_C(1664525)+UINT32_C(1013904223);
		unsigned int key=(random>>16)&(TREE_ITEMS-1U);

		if(present[key])avl_erase(&root,&items[key].node);
		else insert(&root,items+key);
		present[key]=!present[key];
		if(!check(valid(&root,items,present),
			  "random AVL operation preserves all structural invariants"))
			return;
		unsigned int selected=successor_case(&root,iteration&1U);

		if(selected!=UINT_MAX){
			if(iteration&1U)direct_seen=true;
			else nested_seen=true;
			avl_erase(&root,&items[selected].node);
			present[selected]=false;
			if(!check(valid(&root,items,present),
				  "two-child erase preserves every AVL invariant"))
				return;
		}
	}
	check(direct_seen,"two-child erase covers a successor that is its direct right child");
	check(nested_seen,"two-child erase covers a successor reached below its right child");
	for(unsigned int key=0;key<TREE_ITEMS;key++)if(present[key])
		avl_erase(&root,&items[key].node);
	check(!root.node,"two-child successor cleanup leaves no root");
}

static void left_inner_rotation_case(tree_item*items){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	avl_node*root_node=&items[10].node,*left=&items[5].node;
	avl_node*left_left=&items[2].node,*left_right=&items[7].node;
	avl_node*left_right_left=&items[6].node;
	avl_node*left_right_right=&items[8].node;
	avl_node*right=&items[15].node,*right_left=&items[12].node;

	set_node(left_left,left,NULL,NULL,1);
	set_node(left_right_left,left_right,NULL,NULL,1);
	set_node(left_right_right,left_right,NULL,NULL,1);
	set_node(left_right,left,left_right_left,left_right_right,2);
	set_node(left,root_node,left_left,left_right,3);
	set_node(right_left,right,NULL,NULL,1);
	set_node(right,root_node,right_left,NULL,2);
	set_node(root_node,NULL,left,right,4);
	root.node=root_node;
	for(unsigned int key=0;key<TREE_ITEMS;key++)
		present[key]=key==2||key==5||key==6||key==7||key==8||
			key==10||key==12||key==15;
	check(valid(&root,items,present),
	      "left inner-rotation fixture starts as a valid AVL tree");
	avl_erase(&root,&items[12].node);
	present[12]=false;
	check(
		root.node==&items[7].node&&
		node_is(root.node,NULL,&items[5].node,&items[10].node,3)&&
		node_is(&items[5].node,&items[7].node,&items[2].node,&items[6].node,2)&&
		node_is(&items[10].node,&items[7].node,&items[8].node,&items[15].node,2)&&
		node_is(&items[2].node,&items[5].node,NULL,NULL,1)&&
		node_is(&items[6].node,&items[5].node,NULL,NULL,1)&&
		node_is(&items[8].node,&items[10].node,NULL,NULL,1)&&
		node_is(&items[15].node,&items[10].node,NULL,NULL,1)&&
		valid(&root,items,present),
		"left inner-heavy erase performs the expected double rotation"
	);
}

static void right_inner_rotation_case(tree_item*items){
	avl_root root={0};
	bool present[TREE_ITEMS]={0};
	avl_node*root_node=&items[10].node,*left=&items[5].node;
	avl_node*right=&items[15].node;
	avl_node*right_left=&items[13].node,*right_right=&items[18].node;
	avl_node*right_left_left=&items[12].node;
	avl_node*right_left_right=&items[14].node;
	avl_node*left_right=&items[2].node;

	set_node(left_right,left,NULL,NULL,1);
	set_node(left,root_node,left_right,NULL,2);
	set_node(right_left_left,right_left,NULL,NULL,1);
	set_node(right_left_right,right_left,NULL,NULL,1);
	set_node(right_left,right,right_left_left,right_left_right,2);
	set_node(right_right,right,NULL,NULL,1);
	set_node(right,root_node,right_left,right_right,3);
	set_node(root_node,NULL,left,right,4);
	root.node=root_node;
	for(unsigned int key=0;key<TREE_ITEMS;key++)
		present[key]=key==2||key==5||key==10||key==12||key==13||
			key==14||key==15||key==18;
	check(valid(&root,items,present),
	      "right inner-rotation fixture starts as a valid AVL tree");
	avl_erase(&root,&items[2].node);
	present[2]=false;
	check(
		root.node==&items[13].node&&
		node_is(root.node,NULL,&items[10].node,&items[15].node,3)&&
		node_is(&items[5].node,&items[10].node,NULL,NULL,1)&&
		node_is(&items[10].node,&items[13].node,&items[5].node,&items[12].node,2)&&
		node_is(&items[12].node,&items[10].node,NULL,NULL,1)&&
		node_is(&items[14].node,&items[15].node,NULL,NULL,1)&&
		node_is(&items[15].node,&items[13].node,&items[14].node,&items[18].node,2)&&
		node_is(&items[18].node,&items[15].node,NULL,NULL,1)&&
		valid(&root,items,present),
		"right inner-heavy erase performs the expected double rotation"
	);
}

static void inner_rotation_cases(tree_item*items){
	left_inner_rotation_case(items);
	right_inner_rotation_case(items);
}

static int avltree_selftest(void){
	passed=failed=0;
	tree_item*items=calloc(TREE_ITEMS,sizeof(*items));
	if(!items)return ENOMEM;
	for(unsigned i=0;i<TREE_ITEMS;i++)items[i].key=i;
	bool healthy=true;
	for(tree_pattern pattern=TREE_ASCENDING;pattern<TREE_PATTERNS&&healthy;pattern++)healthy=ordered_case(items,pattern);
	if(healthy){
		successor_cases(items);
		inner_rotation_cases(items);
	}
	if(healthy)mixed_case(items);
	if(healthy)augmented_case(items);
	free(items);
	log_info("AVL tree self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(avltree,"avltree","intrusive AVL ordering, deletion and reuse",avltree_selftest,SELFTEST_DEFAULT);
