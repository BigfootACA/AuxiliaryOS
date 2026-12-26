/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"production-accessibility.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define PRODUCTION_ACCESSIBILITY_HASH_OFFSET UINT64_C(1469598103934665603)
#define PRODUCTION_ACCESSIBILITY_HASH_PRIME UINT64_C(1099511628211)

typedef struct production_accessibility_perform_context{
	desktop_shell_production_accessibility_surface*surface;
	desktop_shell_production_accessibility_command*command;
	bool bound;
}production_accessibility_perform_context;

static desktop_shell_production_accessibility_surface*production_accessibility_surface(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind
){
	if(!accessibility||(int)kind<0||
		kind>=DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_SURFACE_COUNT){errno=EINVAL;return NULL;}
	return &accessibility->surfaces[kind];
}

static void production_accessibility_free_text(
	desktop_shell_production_accessibility_surface*surface
){
	if(!surface||!surface->bindings)return;
	for(size_t index=0;index<surface->tree.count;index++){
		free(surface->bindings[index].name);
		free(surface->bindings[index].value);
		free(surface->bindings[index].description);
		surface->bindings[index]=(desktop_shell_production_accessibility_binding){0};
	}
}

static int production_accessibility_reserve(
	desktop_shell_production_accessibility_surface*surface,size_t required
){
	gui_accessibility_node*nodes;
	desktop_shell_production_accessibility_binding*bindings;
	size_t capacity;
	if(required>WINDOW_ACCESSIBILITY_NODE_MAX){errno=E2BIG;return -1;}
	if(required<=surface->capacity)return 0;
	capacity=surface->capacity?:DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>WINDOW_ACCESSIBILITY_NODE_MAX/2U){capacity=WINDOW_ACCESSIBILITY_NODE_MAX;break;}
		capacity*=2U;
	}
	if(!(nodes=calloc(capacity,sizeof(nodes[0]))))return -1;
	if(!(bindings=calloc(capacity,sizeof(bindings[0])))){free(nodes);return -1;}
	if(surface->tree.count){
		memcpy(nodes,surface->nodes,surface->tree.count*sizeof(nodes[0]));
		memcpy(bindings,surface->bindings,surface->tree.count*sizeof(bindings[0]));
	}
	free(surface->nodes);
	free(surface->bindings);
	surface->nodes=nodes;
	surface->bindings=bindings;
	surface->capacity=capacity;
	surface->tree.nodes=nodes;
	surface->tree.capacity=capacity;
	return 0;
}

static uint64_t production_accessibility_hash_bytes(
	uint64_t hash,const void*data,size_t length
){
	const uint8_t*bytes=data;
	for(size_t index=0;index<length;index++){
		hash^=bytes[index];
		hash*=PRODUCTION_ACCESSIBILITY_HASH_PRIME;
	}
	return hash;
}

static uint64_t production_accessibility_hash_text(
	uint64_t hash,const char*text
){
	size_t length=text?strlen(text):0;
	hash=production_accessibility_hash_bytes(hash,&length,sizeof(length));
	return production_accessibility_hash_bytes(hash,text,length);
}

static char*production_accessibility_duplicate(const char*text){
	if(!text)return NULL;
	return strdup(text);
}

static int production_accessibility_add_internal(
	desktop_shell_production_accessibility_surface*surface,
	const desktop_shell_production_accessibility_node*description
){
	desktop_shell_production_accessibility_binding binding={
		.action=description->command_action,
		.command=description->command,
	};
	gui_accessibility_node node={
		.id=description->id,
		.parent_id=description->parent_id,
		.role=description->role,
		.state=description->state&~GUI_ACCESSIBILITY_STATE_FOCUSED,
		.actions=description->actions,
		.frame=description->frame,
	};
	uint64_t hash;
	size_t index;
	if(!surface||!surface->initialized||!description||!description->id){errno=EINVAL;return -1;}
	if(gui_accessibility_find(&surface->tree,description->id)){errno=EEXIST;return -1;}
	if((int)description->command_action<0||
		description->command_action>GUI_ACCESSIBILITY_ACTION_COUNT||
		(int)description->command.kind<DESKTOP_SHELL_PRODUCTION_COMMAND_NONE||
		description->command.kind>DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU||
		(description->command_action<GUI_ACCESSIBILITY_ACTION_COUNT&&
		 !(description->actions&GUI_ACCESSIBILITY_ACTION_BIT(description->command_action)))||
		(description->command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_NONE&&
		 description->command_action<GUI_ACCESSIBILITY_ACTION_COUNT)||
		(description->command.kind!=DESKTOP_SHELL_PRODUCTION_COMMAND_NONE&&
		 description->command_action==GUI_ACCESSIBILITY_ACTION_COUNT)){
		errno=EINVAL;
		return -1;
	}
	if(production_accessibility_reserve(surface,surface->tree.count+1U)<0)return -1;
	if(description->name&&!(binding.name=production_accessibility_duplicate(description->name)))goto fail;
	if(description->value&&!(binding.value=production_accessibility_duplicate(description->value)))goto fail;
	if(description->description&&
		!(binding.description=production_accessibility_duplicate(description->description)))goto fail;
	node.name=binding.name,node.name_length=binding.name?strlen(binding.name):0;
	node.value=binding.value,node.value_length=binding.value?strlen(binding.value):0;
	node.description=binding.description;
	node.description_length=binding.description?strlen(binding.description):0;
	if(surface->focused_id==node.id&&
		(node.actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS))&&
		!(node.state&(GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_HIDDEN)))
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	index=surface->tree.count;
	if(gui_accessibility_upsert(&surface->tree,&node)<0)goto fail;
	surface->bindings[index]=binding;
	hash=surface->hash;
	hash=production_accessibility_hash_bytes(hash,&node.id,sizeof(node.id));
	hash=production_accessibility_hash_bytes(hash,&node.parent_id,sizeof(node.parent_id));
	hash=production_accessibility_hash_bytes(hash,&node.role,sizeof(node.role));
	hash=production_accessibility_hash_bytes(hash,&node.state,sizeof(node.state));
	hash=production_accessibility_hash_bytes(hash,&node.actions,sizeof(node.actions));
	hash=production_accessibility_hash_bytes(hash,&node.frame,sizeof(node.frame));
	hash=production_accessibility_hash_text(hash,binding.name);
	hash=production_accessibility_hash_text(hash,binding.value);
	hash=production_accessibility_hash_text(hash,binding.description);
	hash=production_accessibility_hash_bytes(hash,&binding.action,sizeof(binding.action));
	hash=production_accessibility_hash_bytes(
		hash,&binding.command.kind,sizeof(binding.command.kind)
	);
	hash=production_accessibility_hash_bytes(
		hash,&binding.command.value,sizeof(binding.command.value)
	);
	hash=production_accessibility_hash_bytes(
		hash,&binding.command.birth,sizeof(binding.command.birth)
	);
	surface->hash=hash;
	return 0;
fail:
	free(binding.name);
	free(binding.value);
	free(binding.description);
	return -1;
}

int desktop_shell_production_accessibility_init(
	desktop_shell_production_accessibility*accessibility
){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	for(size_t index=0;index<DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_SURFACE_COUNT;index++){
		desktop_shell_production_accessibility_surface*surface=&accessibility->surfaces[index];
		if(production_accessibility_reserve(
			surface,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_INITIAL_CAPACITY
		)<0){desktop_shell_production_accessibility_destroy(accessibility);return -1;}
		if(gui_accessibility_tree_init(&surface->tree,surface->nodes,surface->capacity)<0){
			desktop_shell_production_accessibility_destroy(accessibility);
			return -1;
		}
		surface->initialized=true;
	}
	return 0;
}

void desktop_shell_production_accessibility_destroy(
	desktop_shell_production_accessibility*accessibility
){
	if(!accessibility)return;
	for(size_t index=0;index<DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_SURFACE_COUNT;index++){
		desktop_shell_production_accessibility_surface*surface=&accessibility->surfaces[index];
		production_accessibility_free_text(surface);
		free(surface->nodes);
		free(surface->bindings);
	}
	memset(accessibility,0,sizeof(*accessibility));
}

int desktop_shell_production_accessibility_begin(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	uint32_t width,uint32_t height,const char*name,const char*value
){
	desktop_shell_production_accessibility_surface*surface;
	desktop_shell_production_accessibility_node node;
	uint64_t root_id,window_id;
	if(!width||!height||!name){errno=EINVAL;return -1;}
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	if(!surface->initialized){errno=EINVAL;return -1;}
	production_accessibility_free_text(surface);
	if(gui_accessibility_tree_init(&surface->tree,surface->nodes,surface->capacity)<0)return -1;
	surface->hash=PRODUCTION_ACCESSIBILITY_HASH_OFFSET;
	root_id=kind==DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN?
		DESKTOP_SHELL_PRODUCTION_MAIN_ROOT_ID:DESKTOP_SHELL_PRODUCTION_LAUNCHER_ROOT_ID;
	window_id=kind==DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN?
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID:DESKTOP_SHELL_PRODUCTION_LAUNCHER_WINDOW_ID;
	node=(desktop_shell_production_accessibility_node){
		.id=root_id,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame={.width=width,.height=height},
		.name=name,
		.value=value,
		.command_action=GUI_ACCESSIBILITY_ACTION_COUNT,
	};
	if(production_accessibility_add_internal(surface,&node)<0)return -1;
	node=(desktop_shell_production_accessibility_node){
		.id=window_id,
		.parent_id=root_id,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame={.width=width,.height=height},
		.name=name,
		.command_action=GUI_ACCESSIBILITY_ACTION_COUNT,
	};
	return production_accessibility_add_internal(surface,&node);
}

int desktop_shell_production_accessibility_add(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	const desktop_shell_production_accessibility_node*node
){
	desktop_shell_production_accessibility_surface*surface;
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	return production_accessibility_add_internal(surface,node);
}

int desktop_shell_production_accessibility_publish(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	gui_window_client*client
){
	desktop_shell_production_accessibility_surface*surface;
	uint64_t generation;
	if(!client){errno=EINVAL;return -1;}
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	surface->focused_id=surface->tree.focused_id;
	if(!client->caps_valid&&gui_window_client_get_caps(client,NULL)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(surface->published&&surface->hash==surface->published_hash&&
		surface->tree.count==surface->published_count)return 0;
	if(gui_window_client_accessibility_set(client,&surface->tree,&generation)<0)return -1;
	surface->snapshot_generation=generation;
	surface->published_hash=surface->hash;
	surface->published_count=surface->tree.count;
	surface->published=true;
	return 0;
}

int desktop_shell_production_accessibility_clear(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	gui_window_client*client
){
	desktop_shell_production_accessibility_surface*surface;
	uint64_t generation;
	if(!client){errno=EINVAL;return -1;}
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	production_accessibility_free_text(surface);
	if(gui_accessibility_tree_init(&surface->tree,surface->nodes,surface->capacity)<0)return -1;
	surface->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	surface->hash=PRODUCTION_ACCESSIBILITY_HASH_OFFSET;
	if(!client->caps_valid&&gui_window_client_get_caps(client,NULL)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(surface->published&&!surface->published_count)return 0;
	if(gui_window_client_accessibility_set(client,&surface->tree,&generation)<0)return -1;
	surface->snapshot_generation=generation;
	surface->published_hash=surface->hash;
	surface->published_count=0;
	surface->published=true;
	return 0;
}

static int production_accessibility_action(
	void*opaque,const gui_accessibility_node*node,
	gui_accessibility_action action,int64_t value
){
	production_accessibility_perform_context*context=opaque;
	size_t index;
	(void)value;
	if(!context||!context->surface||!node){errno=EINVAL;return -1;}
	index=(size_t)(node-context->surface->tree.nodes);
	if(index>=context->surface->tree.count){errno=EINVAL;return -1;}
	if(context->surface->bindings[index].action!=action)return 0;
	if(context->command)*context->command=context->surface->bindings[index].command;
	context->bound=true;
	return 0;
}

int desktop_shell_production_accessibility_perform(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	uint64_t id,gui_accessibility_action action,int64_t value,
	desktop_shell_production_accessibility_command*command
){
	desktop_shell_production_accessibility_surface*surface;
	production_accessibility_perform_context context;
	const gui_accessibility_node*node;
	int result;
	if(command)*command=(desktop_shell_production_accessibility_command){0};
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	if(!(node=gui_accessibility_find(&surface->tree,id))){errno=ENOENT;return -1;}
	context=(production_accessibility_perform_context){
		.surface=surface,
		.command=command,
	};
	if(action!=GUI_ACCESSIBILITY_ACTION_FOCUS&&
		(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS))){
		if(gui_accessibility_perform(
			&surface->tree,id,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL
		)<0)return -1;
	}
	result=gui_accessibility_perform(
		&surface->tree,id,action,value,production_accessibility_action,&context
	);
	if(result<0)return -1;
	surface->focused_id=surface->tree.focused_id;
	if(context.bound||result>0)surface->published=false;
	return context.bound?1:result;
}

int desktop_shell_production_accessibility_handle_event(
	desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind,
	const struct window_event*event,
	desktop_shell_production_accessibility_command*command
){
	desktop_shell_production_accessibility_surface*surface;
	if(!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION||
		event->accessibility.action>=WINDOW_ACCESSIBILITY_ACTION_COUNT){errno=EPROTO;return -1;}
	if(!(surface=production_accessibility_surface(accessibility,kind)))return -1;
	if(!surface->snapshot_generation||
		event->accessibility.snapshot_generation!=surface->snapshot_generation){errno=EAGAIN;return -1;}
	return desktop_shell_production_accessibility_perform(
		accessibility,kind,event->accessibility.node_id,
		(gui_accessibility_action)event->accessibility.action,
		event->accessibility.value,command
	);
}

const gui_accessibility_tree*desktop_shell_production_accessibility_tree(
	const desktop_shell_production_accessibility*accessibility,
	desktop_shell_production_accessibility_surface_kind kind
){
	if(!accessibility||(int)kind<0||
		kind>=DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_SURFACE_COUNT)return NULL;
	return &accessibility->surfaces[kind].tree;
}

uint64_t desktop_shell_production_accessibility_desktop_id(uint32_t id){
	return DESKTOP_SHELL_PRODUCTION_DESKTOP_BASE+(uint64_t)id;
}

uint64_t desktop_shell_production_accessibility_app_id(size_t index){
#if WORD_SIZE==8
	if(index>UINT64_MAX-DESKTOP_SHELL_PRODUCTION_APP_BASE)return GUI_ACCESSIBILITY_ID_NONE;
#endif
	return DESKTOP_SHELL_PRODUCTION_APP_BASE+(uint64_t)index;
}

uint64_t desktop_shell_production_accessibility_task_id(uint32_t id){
	return DESKTOP_SHELL_PRODUCTION_TASK_BASE+(uint64_t)id;
}

uint64_t desktop_shell_production_accessibility_taskbar_app_id(size_t index){
	return DESKTOP_SHELL_PRODUCTION_TASKBAR_APP_BASE+(uint64_t)index;
}

uint64_t desktop_shell_production_accessibility_task_close_id(uint32_t id){
	return DESKTOP_SHELL_PRODUCTION_TASK_CLOSE_BASE+(uint64_t)id;
}

uint64_t desktop_shell_production_accessibility_task_menu_id(uint32_t id){
	return DESKTOP_SHELL_PRODUCTION_TASK_MENU_BASE+(uint64_t)id;
}

uint64_t desktop_shell_production_accessibility_notification_action_id(
	uint32_t id,uint32_t action_index
){
	return DESKTOP_SHELL_PRODUCTION_NOTIFICATION_ACTION_BASE+
		((uint64_t)id<<8)+action_index;
}
