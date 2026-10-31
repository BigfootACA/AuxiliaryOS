/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/accessibility.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

#define GUI_ACCESSIBILITY_STATE_MASK \
	(GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_FOCUSED|\
	 GUI_ACCESSIBILITY_STATE_SELECTED|GUI_ACCESSIBILITY_STATE_CHECKED|\
	 GUI_ACCESSIBILITY_STATE_EXPANDED|GUI_ACCESSIBILITY_STATE_BUSY|\
	 GUI_ACCESSIBILITY_STATE_READ_ONLY|GUI_ACCESSIBILITY_STATE_MULTILINE|\
	 GUI_ACCESSIBILITY_STATE_HIDDEN|GUI_ACCESSIBILITY_STATE_PROTECTED)
#define GUI_ACCESSIBILITY_ACTION_MASK \
	((UINT32_C(1)<<GUI_ACCESSIBILITY_ACTION_COUNT)-1)
#define GUI_ACCESSIBILITY_REMOVE_MARK UINT32_C(0x80000000)

static uint64_t accessibility_next_generation(uint64_t generation){
	generation++;
	return generation?:1;
}

static bool accessibility_tree_valid(const gui_accessibility_tree*tree){
	return tree&&tree->nodes&&tree->capacity&&tree->count<=tree->capacity&&
		tree->capacity<=(size_t)INT_MAX;
}

static gui_accessibility_node*accessibility_find_mutable(
	gui_accessibility_tree*tree,uint64_t id
){
	if(!accessibility_tree_valid(tree)||!id)return NULL;
	for(size_t index=0;index<tree->count;index++)
		if(tree->nodes[index].id==id)return &tree->nodes[index];
	return NULL;
}

const gui_accessibility_node*gui_accessibility_find(
	const gui_accessibility_tree*tree,uint64_t id
){
	if(!accessibility_tree_valid(tree)||!id)return NULL;
	for(size_t index=0;index<tree->count;index++)
		if(tree->nodes[index].id==id)return &tree->nodes[index];
	return NULL;
}

int gui_accessibility_tree_init(
	gui_accessibility_tree*tree,gui_accessibility_node*nodes,size_t capacity
){
	if(!tree||!nodes||!capacity){errno=EINVAL;return -1;}
	if(capacity>(size_t)INT_MAX||capacity>SIZE_MAX/sizeof(nodes[0])){
		errno=EOVERFLOW;
		return -1;
	}
	*tree=(gui_accessibility_tree){
		.nodes=nodes,
		.capacity=capacity,
		.generation=1,
	};
	memset(nodes,0,capacity*sizeof(nodes[0]));
	return 0;
}

static int accessibility_validate_text(const char*text,size_t length){
	if(length&&!text){errno=EINVAL;return -1;}
	return 0;
}

static int accessibility_validate_parent(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	uint64_t parent=node->parent_id;
	for(size_t depth=0;parent;depth++){
		const gui_accessibility_node*found;
		if(parent==node->id){errno=ELOOP;return -1;}
		if(depth>=tree->count){errno=ELOOP;return -1;}
		if(!(found=gui_accessibility_find(tree,parent))){errno=ENOENT;return -1;}
		parent=found->parent_id;
	}
	return 0;
}

static bool accessibility_parent_has_state(
	const gui_accessibility_tree*tree,uint64_t parent,uint32_t state
){
	for(size_t depth=0;parent&&depth<tree->count;depth++){
		const gui_accessibility_node*node=gui_accessibility_find(tree,parent);
		if(!node)return false;
		if(node->state&state)return true;
		parent=node->parent_id;
	}
	return false;
}

static bool accessibility_effectively_blocked(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	uint32_t state=GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_HIDDEN;
	return (node->state&state)||
		accessibility_parent_has_state(tree,node->parent_id,state);
}

static int accessibility_validate_node(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	if(!node||!node->id||(int)node->role<0||
		node->role>=GUI_ACCESSIBILITY_ROLE_COUNT||
		(node->state&~GUI_ACCESSIBILITY_STATE_MASK)||
		(node->actions&~GUI_ACCESSIBILITY_ACTION_MASK)){
		errno=EINVAL;
		return -1;
	}
	if(node->next_id==node->id||node->previous_id==node->id)
		goto invalid;
	for(size_t index=0;index<GUI_ACCESSIBILITY_DIRECTION_COUNT;index++)
		if(node->directional[index]==node->id)goto invalid;
	if(accessibility_validate_text(node->name,node->name_length)<0||
		accessibility_validate_text(node->value,node->value_length)<0||
		accessibility_validate_text(node->description,node->description_length)<0){
		return -1;
	}
	if((node->state&GUI_ACCESSIBILITY_STATE_FOCUSED)&&
		(!(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS))||
		 (node->state&(GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_HIDDEN)))){
		errno=EINVAL;
		return -1;
	}
	if(node->numeric&&(node->value_minimum>node->value_maximum||
		node->value_now<node->value_minimum||node->value_now>node->value_maximum||
		node->value_step<=0)){
		errno=ERANGE;
		return -1;
	}
	if(accessibility_validate_parent(tree,node)<0)return -1;
	if((node->state&GUI_ACCESSIBILITY_STATE_FOCUSED)&&
		accessibility_parent_has_state(
			tree,node->parent_id,
			GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_HIDDEN
		)){
		errno=EINVAL;
		return -1;
	}
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

static void accessibility_focus_raw(
	gui_accessibility_tree*tree,uint64_t focused_id
){
	for(size_t index=0;index<tree->count;index++){
		if(tree->nodes[index].id==focused_id)
			tree->nodes[index].state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		else tree->nodes[index].state&=~GUI_ACCESSIBILITY_STATE_FOCUSED;
	}
	tree->focused_id=focused_id;
}

int gui_accessibility_upsert(
	gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	gui_accessibility_node*target;
	if(!accessibility_tree_valid(tree)||!node){errno=EINVAL;return -1;}
	if(accessibility_validate_node(tree,node)<0)return -1;
	target=accessibility_find_mutable(tree,node->id);
	if(!target){
		if(tree->count>=tree->capacity){errno=ENOSPC;return -1;}
		target=&tree->nodes[tree->count++];
	}
	*target=*node;
	if(node->state&GUI_ACCESSIBILITY_STATE_FOCUSED)
		accessibility_focus_raw(tree,node->id);
	else{
		gui_accessibility_node*focused=accessibility_find_mutable(tree,tree->focused_id);
		if(!focused||tree->focused_id==node->id||
			accessibility_effectively_blocked(tree,focused))
			accessibility_focus_raw(tree,GUI_ACCESSIBILITY_ID_NONE);
	}
	tree->generation=accessibility_next_generation(tree->generation);
	return 0;
}

static bool accessibility_descends_from(
	const gui_accessibility_tree*tree,uint64_t id,uint64_t ancestor
){
	for(size_t depth=0;id&&depth<=tree->count;depth++){
		const gui_accessibility_node*node;
		if(id==ancestor)return true;
		if(!(node=gui_accessibility_find(tree,id)))return false;
		id=node->parent_id;
	}
	return false;
}

int gui_accessibility_remove(gui_accessibility_tree*tree,uint64_t id){
	size_t removed=0,write=0;
	bool focus_removed;
	if(!accessibility_tree_valid(tree)||!id){errno=EINVAL;return -1;}
	if(!gui_accessibility_find(tree,id)){errno=ENOENT;return -1;}
	focus_removed=accessibility_descends_from(tree,tree->focused_id,id);
	for(size_t index=0;index<tree->count;index++)
		if(accessibility_descends_from(tree,tree->nodes[index].id,id))
			tree->nodes[index].state|=GUI_ACCESSIBILITY_REMOVE_MARK;
	for(size_t index=0;index<tree->count;index++){
		if(tree->nodes[index].state&GUI_ACCESSIBILITY_REMOVE_MARK){
			removed++;
			continue;
		}
		if(write!=index)tree->nodes[write]=tree->nodes[index];
		write++;
	}
	memset(tree->nodes+write,0,(tree->count-write)*sizeof(tree->nodes[0]));
	tree->count=write;
	if(focus_removed)
		accessibility_focus_raw(tree,GUI_ACCESSIBILITY_ID_NONE);
	tree->generation=accessibility_next_generation(tree->generation);
	return (int)removed;
}

size_t gui_accessibility_child_count(
	const gui_accessibility_tree*tree,uint64_t parent_id
){
	size_t count=0;
	if(!accessibility_tree_valid(tree))return 0;
	for(size_t index=0;index<tree->count;index++)
		if(tree->nodes[index].parent_id==parent_id)count++;
	return count;
}

int gui_accessibility_child_at(
	const gui_accessibility_tree*tree,uint64_t parent_id,size_t index,
	const gui_accessibility_node**node
){
	if(!accessibility_tree_valid(tree)||!node){errno=EINVAL;return -1;}
	*node=NULL;
	for(size_t current=0;current<tree->count;current++)
		if(tree->nodes[current].parent_id==parent_id){
			if(!index){*node=&tree->nodes[current];return 0;}
			index--;
		}
	errno=ENOENT;
	return -1;
}

static size_t accessibility_depth(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	size_t depth=0;
	for(uint64_t parent=node->parent_id;parent&&depth<tree->count;depth++){
		const gui_accessibility_node*found=gui_accessibility_find(tree,parent);
		if(!found)break;
		parent=found->parent_id;
	}
	return depth;
}

int gui_accessibility_hit_test(
	const gui_accessibility_tree*tree,gui_point point,
	const gui_accessibility_node**node
){
	const gui_accessibility_node*best=NULL;
	size_t best_depth=0;
	if(!accessibility_tree_valid(tree)||!node){errno=EINVAL;return -1;}
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*current=&tree->nodes[index];
		size_t depth;
		if((current->state&GUI_ACCESSIBILITY_STATE_HIDDEN)||
			accessibility_parent_has_state(
				tree,current->parent_id,GUI_ACCESSIBILITY_STATE_HIDDEN
			)||
			!gui_rect_contains(&current->frame,point))continue;
		depth=accessibility_depth(tree,current);
		if(!best||depth>=best_depth)best=current,best_depth=depth;
	}
	*node=best;
	return best?1:0;
}

static bool accessibility_focusable(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node
){
	return !accessibility_effectively_blocked(tree,node)&&
		(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS));
}

static int64_t accessibility_rect_right(const gui_rect*rect){
	return (int64_t)rect->x+rect->width;
}

static int64_t accessibility_rect_bottom(const gui_rect*rect){
	return (int64_t)rect->y+rect->height;
}

static int64_t accessibility_rect_center_x(const gui_rect*rect){
	return (int64_t)rect->x+(int64_t)rect->width/2;
}

static int64_t accessibility_rect_center_y(const gui_rect*rect){
	return (int64_t)rect->y+(int64_t)rect->height/2;
}

static bool accessibility_scope_role(gui_accessibility_role role){
	return role==GUI_ACCESSIBILITY_ROLE_DIALOG||role==GUI_ACCESSIBILITY_ROLE_MENU;
}

static uint64_t accessibility_ancestor_scope(
	const gui_accessibility_tree*tree,uint64_t id,bool modal
){
	for(size_t depth=0;id&&depth<tree->count;depth++){
		const gui_accessibility_node*node=gui_accessibility_find(tree,id);
		if(!node)break;
		id=node->parent_id;
		if(!id)break;
		node=gui_accessibility_find(tree,id);
		if(!node)break;
		if(modal?accessibility_scope_role(node->role):
			node->role==GUI_ACCESSIBILITY_ROLE_LIST)
			return node->id;
	}
	return GUI_ACCESSIBILITY_ID_NONE;
}

static uint64_t accessibility_modal_scope(const gui_accessibility_tree*tree){
	uint64_t scope=GUI_ACCESSIBILITY_ID_NONE,active=GUI_ACCESSIBILITY_ID_NONE;
	if(tree->focused_id)
		scope=accessibility_ancestor_scope(tree,tree->focused_id,true);
	if(scope)return scope;
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*node=&tree->nodes[index];
		if(!accessibility_scope_role(node->role)||
			accessibility_effectively_blocked(tree,node))continue;
		active=node->id;
	}
	return active;
}

static uint64_t accessibility_directional_link(
	const gui_accessibility_tree*tree,const gui_accessibility_node*node,
	gui_accessibility_direction direction
){
	uint64_t id;
	const gui_accessibility_node*target;
	if(!node||(unsigned)direction>=GUI_ACCESSIBILITY_DIRECTION_COUNT)return 0;
	id=node->directional[direction];
	if(!id||id==node->id)return 0;
	target=gui_accessibility_find(tree,id);
	if(!target||!accessibility_focusable(tree,target))return 0;
	return id;
}

static int64_t accessibility_cross_gap(
	const gui_rect*first,const gui_rect*second,bool vertical
){
	if(vertical){
		if(accessibility_rect_right(first)<second->x)
			return (int64_t)second->x-accessibility_rect_right(first);
		if(accessibility_rect_right(second)<first->x)
			return (int64_t)first->x-accessibility_rect_right(second);
		return 0;
	}
	if(accessibility_rect_bottom(first)<second->y)
		return (int64_t)second->y-accessibility_rect_bottom(first);
	if(accessibility_rect_bottom(second)<first->y)
		return (int64_t)first->y-accessibility_rect_bottom(second);
	return 0;
}

static bool accessibility_direction_score(
	const gui_rect*from,const gui_rect*to,gui_accessibility_direction direction,
	bool rtl,bool wrap,int64_t*score
){
	bool vertical=direction==GUI_ACCESSIBILITY_DIRECTION_UP||
		direction==GUI_ACCESSIBILITY_DIRECTION_DOWN;
	bool negative=direction==GUI_ACCESSIBILITY_DIRECTION_LEFT||
		direction==GUI_ACCESSIBILITY_DIRECTION_UP;
	int64_t from_center,to_center,primary,cross;
	if(rtl&&(direction==GUI_ACCESSIBILITY_DIRECTION_LEFT||
		direction==GUI_ACCESSIBILITY_DIRECTION_RIGHT))negative=!negative;
	if(vertical){
		from_center=accessibility_rect_center_y(from);
		to_center=accessibility_rect_center_y(to);
	}else{
		from_center=accessibility_rect_center_x(from);
		to_center=accessibility_rect_center_x(to);
	}
	if(wrap?(negative?to_center<=from_center:to_center>=from_center):
		(negative?to_center>=from_center:to_center<=from_center))return false;
	if(wrap&&vertical)primary=negative?-to_center:to_center;
	else if(wrap)primary=negative?-to_center:to_center;
	else if(vertical){
		primary=negative?from->y-accessibility_rect_bottom(to):
			to->y-accessibility_rect_bottom(from);
	}else{
		primary=negative?from->x-accessibility_rect_right(to):
			to->x-accessibility_rect_right(from);
	}
	if(!wrap&&primary<0)primary=0;
	cross=accessibility_cross_gap(from,to,vertical);
	*score=wrap?primary*INT64_C(1000000)+cross:primary+cross*2;
	return true;
}

static uint64_t accessibility_spatial_target(
	const gui_accessibility_tree*tree,const gui_accessibility_node*focused,
	gui_accessibility_direction direction,bool wrap,uint64_t modal_scope,
	uint64_t list_scope
){
	uint64_t best=GUI_ACCESSIBILITY_ID_NONE,explicit;
	int64_t best_score=INT64_MAX;
	bool vertical=direction==GUI_ACCESSIBILITY_DIRECTION_UP||
		direction==GUI_ACCESSIBILITY_DIRECTION_DOWN;
	if((explicit=accessibility_directional_link(tree,focused,direction))&&
		(!modal_scope||accessibility_descends_from(tree,explicit,modal_scope)))
		return explicit;
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*node=&tree->nodes[index];
		int64_t score;
		if(node->id==focused->id||!accessibility_focusable(tree,node))continue;
		if(modal_scope&&!accessibility_descends_from(tree,node->id,modal_scope))continue;
		if(list_scope&&vertical&&
			!accessibility_descends_from(tree,node->id,list_scope))continue;
		if(!accessibility_direction_score(
			&focused->frame,&node->frame,direction,tree->rtl,wrap,&score
		))continue;
		if(score>=best_score)continue;
		best=node->id,best_score=score;
	}
	return best;
}

static bool accessibility_move_to(
	gui_accessibility_tree*tree,uint64_t id,uint64_t*focused_id
){
	if(!id||id==tree->focused_id){if(focused_id)*focused_id=tree->focused_id;return false;}
	accessibility_focus_raw(tree,id);
	tree->generation=accessibility_next_generation(tree->generation);
	if(focused_id)*focused_id=tree->focused_id;
	return true;
}

int gui_accessibility_move_focus_directional(
	gui_accessibility_tree*tree,gui_accessibility_direction direction,bool wrap,
	uint64_t*focused_id
){
	const gui_accessibility_node*focused;
	uint64_t target,scope,list_scope=GUI_ACCESSIBILITY_ID_NONE;
	if(!accessibility_tree_valid(tree)||(unsigned)direction>=GUI_ACCESSIBILITY_DIRECTION_COUNT){
		errno=EINVAL;
		return -1;
	}
	if(!tree->count){if(focused_id)*focused_id=GUI_ACCESSIBILITY_ID_NONE;return 0;}
	scope=accessibility_modal_scope(tree);
	focused=gui_accessibility_find(tree,tree->focused_id);
	if(!focused){
		for(size_t index=0;index<tree->count;index++){
			const gui_accessibility_node*node=&tree->nodes[index];
			if(!accessibility_focusable(tree,node))continue;
			if(scope&&!accessibility_descends_from(tree,node->id,scope))continue;
			return accessibility_move_to(tree,node->id,focused_id);
		}
		if(focused_id)*focused_id=GUI_ACCESSIBILITY_ID_NONE;
		return 0;
	}
	if(direction==GUI_ACCESSIBILITY_DIRECTION_UP||
		direction==GUI_ACCESSIBILITY_DIRECTION_DOWN)
		list_scope=accessibility_ancestor_scope(tree,focused->id,false);
	target=accessibility_spatial_target(
		tree,focused,direction,wrap,scope,list_scope
	);
	if(target)return accessibility_move_to(tree,target,focused_id);
	if(focused_id)*focused_id=tree->focused_id;
	return 0;
}

int gui_accessibility_move_focus(
	gui_accessibility_tree*tree,int direction,bool wrap,uint64_t*focused_id
){
	uint64_t scope;
	int64_t start;
	if(!accessibility_tree_valid(tree)||!direction){errno=EINVAL;return -1;}
	if(!tree->count){if(focused_id)*focused_id=GUI_ACCESSIBILITY_ID_NONE;return 0;}
	scope=accessibility_modal_scope(tree);
	if(tree->focused_id){
		gui_accessibility_node*focused=accessibility_find_mutable(tree,tree->focused_id);
		uint64_t link=focused?(direction>0?focused->next_id:focused->previous_id):0;
		const gui_accessibility_node*target=link?gui_accessibility_find(tree,link):NULL;
		if(target&&target->id!=tree->focused_id&&
			accessibility_focusable(tree,target)&&
			(!scope||accessibility_descends_from(tree,target->id,scope)))
			return accessibility_move_to(tree,target->id,focused_id);
		start=focused?(int64_t)(focused-tree->nodes):(direction>0?-1:(int64_t)tree->count);
	}else start=direction>0?-1:(int64_t)tree->count;
	for(size_t step=1;step<=tree->count;step++){
		int64_t position=start+(direction>0?(int64_t)step:-(int64_t)step);
		size_t index;
		if(!wrap&&(position<0||(uint64_t)position>=tree->count))break;
		position%=(int64_t)tree->count;
		if(position<0)position+=(int64_t)tree->count;
		index=(size_t)position;
		if(!accessibility_focusable(tree,&tree->nodes[index])||
			tree->nodes[index].id==tree->focused_id||
			(scope&&!accessibility_descends_from(
				tree,tree->nodes[index].id,scope)))continue;
		accessibility_focus_raw(tree,tree->nodes[index].id);
		tree->generation=accessibility_next_generation(tree->generation);
		if(focused_id)*focused_id=tree->focused_id;
		return 1;
	}
	if(focused_id)*focused_id=tree->focused_id;
	return 0;
}

int gui_accessibility_focus_save(gui_accessibility_tree*tree){
	if(!accessibility_tree_valid(tree)){errno=EINVAL;return -1;}
	tree->restore_id=tree->focused_id;
	return tree->restore_id?1:0;
}

int gui_accessibility_focus_restore(
	gui_accessibility_tree*tree,uint64_t*focused_id
){
	uint64_t restore;
	const gui_accessibility_node*node;
	if(!accessibility_tree_valid(tree)){errno=EINVAL;return -1;}
	restore=tree->restore_id,tree->restore_id=GUI_ACCESSIBILITY_ID_NONE;
	node=restore?gui_accessibility_find(tree,restore):NULL;
	if(!node||!accessibility_focusable(tree,node)){
		if(focused_id)*focused_id=tree->focused_id;
		return 0;
	}
	if(tree->focused_id==restore){if(focused_id)*focused_id=restore;return 0;}
	accessibility_focus_raw(tree,restore);
	tree->generation=accessibility_next_generation(tree->generation);
	if(focused_id)*focused_id=restore;
	return 1;
}

static int64_t accessibility_value_step(
	const gui_accessibility_node*node,bool increase
){
	int64_t step=(int64_t)node->value_step;
	int64_t value=(int64_t)node->value_now+(increase?step:-step);
	if(value<node->value_minimum)return node->value_minimum;
	if(value>node->value_maximum)return node->value_maximum;
	return (int64_t)value;
}

int gui_accessibility_perform(
	gui_accessibility_tree*tree,uint64_t id,gui_accessibility_action action,
	int64_t value,gui_accessibility_action_fn handler,void*opaque
){
	gui_accessibility_node*node;
	bool changed=false;
	if(!accessibility_tree_valid(tree)||(int)action<0||action>=GUI_ACCESSIBILITY_ACTION_COUNT){errno=EINVAL;return -1;}
	if(!(node=accessibility_find_mutable(tree,id))){errno=ENOENT;return -1;}
	if(accessibility_effectively_blocked(tree,node)){
		errno=EACCES;
		return -1;
	}
	if(!(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(action))){errno=ENOTSUP;return -1;}
	if((action==GUI_ACCESSIBILITY_ACTION_INCREMENT||
		action==GUI_ACCESSIBILITY_ACTION_DECREMENT||
		action==GUI_ACCESSIBILITY_ACTION_SET_VALUE)&&!node->numeric){
		errno=ENOTSUP;
		return -1;
	}
	if(handler&&handler(opaque,node,action,value)<0)return -1;
	switch(action){
	case GUI_ACCESSIBILITY_ACTION_FOCUS:
		if(tree->focused_id!=id){accessibility_focus_raw(tree,id);changed=true;}
		break;
	case GUI_ACCESSIBILITY_ACTION_TOGGLE:
		node->state^=GUI_ACCESSIBILITY_STATE_CHECKED,changed=true;
		break;
	case GUI_ACCESSIBILITY_ACTION_INCREMENT:
	case GUI_ACCESSIBILITY_ACTION_DECREMENT:{
		int64_t next;
		next=accessibility_value_step(node,action==GUI_ACCESSIBILITY_ACTION_INCREMENT);
		if(next!=node->value_now)node->value_now=next,changed=true;
		break;
	}
	case GUI_ACCESSIBILITY_ACTION_SET_VALUE:
		if(value<node->value_minimum)value=node->value_minimum;
		if(value>node->value_maximum)value=node->value_maximum;
		if(value!=node->value_now)node->value_now=value,changed=true;
		break;
	case GUI_ACCESSIBILITY_ACTION_ACTIVATE:break;
	case GUI_ACCESSIBILITY_ACTION_COUNT:errno=EINVAL;return -1;
	}
	if(changed)tree->generation=accessibility_next_generation(tree->generation);
	return changed?1:0;
}
