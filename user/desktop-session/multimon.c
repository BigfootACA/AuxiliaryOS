/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"multimon.h"
#include<errno.h>
#include<string.h>

static desktop_multimon_display*multimon_display(
	desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(model->displays[index].id==id)return &model->displays[index];
	return NULL;
}

static const desktop_multimon_display*multimon_display_const(
	const desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(model->displays[index].id==id)return &model->displays[index];
	return NULL;
}

static desktop_multimon_window*multimon_window(
	desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->window_count;index++)
		if(model->windows[index].id==id)return &model->windows[index];
	return NULL;
}

static const desktop_multimon_window*multimon_window_const(
	const desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->window_count;index++)
		if(model->windows[index].id==id)return &model->windows[index];
	return NULL;
}

static void multimon_bump(desktop_multimon*model){
	model->revision++;
	if(!model->revision)model->revision=1;
}

static void multimon_cancel_for_display(
	desktop_multimon*model,uint32_t display
){
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++){
		desktop_multimon_move*move=&model->moves[index];
		if(move->active&&(move->source_display==display||move->target_display==display))
			move->active=false;
	}
}

static bool multimon_owner_matches(pid_t registered,pid_t requester){
	return !registered||!requester||registered==requester;
}

void desktop_multimon_init(desktop_multimon*model){
	if(!model)return;
	memset(model,0,sizeof(*model));
	model->next_token=1;
	model->revision=1;
}

int desktop_multimon_add_display(
	desktop_multimon*model,uint32_t id,uint32_t workspace_count,uint32_t generation
){
	desktop_multimon_display*display;
	if(!model||id==DESKTOP_MULTIMON_DISPLAY_NONE||
		!workspace_count||workspace_count>DESKTOP_MULTIMON_MAX_WORKSPACES){errno=EINVAL;return -1;}
	display=multimon_display(model,id);
	if(display){
		if(display->present){errno=EEXIST;return -1;}
		display->generation=generation?:display->generation+1U;
		if(!display->generation)display->generation=1;
		display->workspace_count=workspace_count;
		if(display->active_workspace>=workspace_count)
			display->active_workspace=workspace_count-1U;
		display->present=true;
		for(size_t index=0;index<model->window_count;index++){
			desktop_multimon_window*window=&model->windows[index];
			if(!window->parked||window->parked_display!=id)continue;
			window->display=id;
			window->workspace=window->parked_workspace<workspace_count?
				window->parked_workspace:workspace_count-1U;
			window->parked_display=DESKTOP_MULTIMON_DISPLAY_NONE;
			window->parked_workspace=0;
			window->parked=false;
			window->generation++;
			if(!window->generation)window->generation=1;
		}
		multimon_bump(model);
		return 0;
	}
	if(model->display_count>=DESKTOP_MULTIMON_MAX_DISPLAYS){errno=ENOSPC;return -1;}
	display=&model->displays[model->display_count++];
	*display=(desktop_multimon_display){
		.id=id,.generation=generation?:1U,.workspace_count=workspace_count,.present=true,
	};
	multimon_bump(model);
	return 0;
}

int desktop_multimon_remove_display(
	desktop_multimon*model,uint32_t id,uint32_t fallback_display
){
	desktop_multimon_display*display;
	desktop_multimon_display*fallback=NULL;
	if(!model){errno=EINVAL;return -1;}
	display=multimon_display(model,id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(fallback_display!=DESKTOP_MULTIMON_DISPLAY_NONE&&fallback_display!=id){
		fallback=multimon_display(model,fallback_display);
		if(fallback&&!fallback->present)fallback=NULL;
	}
	multimon_cancel_for_display(model,id);
	display->present=false;
	display->generation++;
	if(!display->generation)display->generation=1;
	for(size_t index=0;index<model->window_count;index++){
		desktop_multimon_window*window=&model->windows[index];
		if(window->display!=id)continue;
		if(fallback){
			window->display=fallback->id;
			window->workspace=0;
			window->parked_display=DESKTOP_MULTIMON_DISPLAY_NONE;
			window->parked_workspace=0;
			window->parked=false;
		}else{
			window->parked_display=id;
			window->parked_workspace=window->workspace;
			window->display=DESKTOP_MULTIMON_DISPLAY_NONE;
			window->workspace=0;
			window->parked=true;
		}
		window->generation++;
		if(!window->generation)window->generation=1;
	}
	multimon_bump(model);
	return 0;
}

int desktop_multimon_sync(
	desktop_multimon*model,const uint32_t*ids,const bool*present,
	size_t count,uint32_t workspace_count
){
	if(!model||(!ids&&count)||(!present&&count)||
		count>DESKTOP_MULTIMON_MAX_DISPLAYS||
		!workspace_count||workspace_count>DESKTOP_MULTIMON_MAX_WORKSPACES){errno=EINVAL;return -1;}
	for(size_t index=0;index<count;index++){
		if(ids[index]==DESKTOP_MULTIMON_DISPLAY_NONE){errno=EINVAL;return -1;}
		for(size_t previous=0;previous<index;previous++)
			if(ids[previous]==ids[index]){errno=EEXIST;return -1;}
	}
	/* Add every live output first so removals can always use a live fallback. */
	for(size_t index=0;index<count;index++){
		desktop_multimon_display*display=multimon_display(model,ids[index]);
		if(present[index]&&(!display||!display->present)&&
			desktop_multimon_add_display(model,ids[index],workspace_count,0)<0)
			return -1;
	}
	for(size_t index=0;index<count;index++){
		desktop_multimon_display*display=multimon_display(model,ids[index]);
		if(display&&!present[index]&&display->present){
			uint32_t fallback=DESKTOP_MULTIMON_DISPLAY_NONE;
			for(size_t candidate=0;candidate<count;candidate++)
				if(present[candidate]&&ids[candidate]!=ids[index]){
					fallback=ids[candidate];
					break;
				}
			if(desktop_multimon_remove_display(model,ids[index],fallback)<0)return -1;
		}
	}
	for(size_t index=0;index<model->display_count;index++){
		desktop_multimon_display*display=&model->displays[index];
		bool listed=false;
		for(size_t current=0;current<count;current++)
			if(ids[current]==display->id){listed=true;break;}
		if(!listed&&display->present){
			uint32_t fallback=DESKTOP_MULTIMON_DISPLAY_NONE;
			for(size_t current=0;current<count;current++)
				if(present[current]){fallback=ids[current];break;}
			if(desktop_multimon_remove_display(model,display->id,fallback)<0)return -1;
		}
	}
	return 0;
}

int desktop_multimon_set_workspace(
	desktop_multimon*model,uint32_t display_id,uint32_t workspace,
	uint64_t expected_revision,uint64_t*revision
){
	desktop_multimon_display*display;
	if(!model){errno=EINVAL;return -1;}
	if(expected_revision&&expected_revision!=model->revision){errno=ESTALE;return -1;}
	display=multimon_display(model,display_id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(workspace>=display->workspace_count){errno=EINVAL;return -1;}
	if(display->active_workspace!=workspace){
		display->active_workspace=workspace;
		multimon_bump(model);
	}
	if(revision)*revision=model->revision;
	return 0;
}

uint32_t desktop_multimon_display_workspace(
	const desktop_multimon*model,uint32_t display_id
){
	const desktop_multimon_display*display=multimon_display_const(model,display_id);
	return display&&display->present?display->active_workspace:DESKTOP_MULTIMON_DISPLAY_NONE;
}

int desktop_multimon_register_window_owned(
	desktop_multimon*model,uint32_t id,uint32_t display_id,uint32_t workspace,
	pid_t owner_tgid
){
	const desktop_multimon_display*display;
	if(!model||!id){errno=EINVAL;return -1;}
	if(multimon_window(model,id)){errno=EEXIST;return -1;}
	display=multimon_display_const(model,display_id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(workspace>=display->workspace_count){errno=EINVAL;return -1;}
	if(model->window_count>=DESKTOP_MULTIMON_MAX_WINDOWS){errno=ENOSPC;return -1;}
	model->windows[model->window_count++]=(desktop_multimon_window){
		.id=id,.display=display_id,.workspace=workspace,
		.parked_display=DESKTOP_MULTIMON_DISPLAY_NONE,.generation=1,
		.owner_tgid=owner_tgid,
	};
	multimon_bump(model);
	return 0;
}

int desktop_multimon_register_window(
	desktop_multimon*model,uint32_t id,uint32_t display_id,uint32_t workspace
){
	return desktop_multimon_register_window_owned(
		model,id,display_id,workspace,0
	);
}

int desktop_multimon_unregister_window_owned(
	desktop_multimon*model,uint32_t id,pid_t owner_tgid
){
	desktop_multimon_window*window;
	if(!model){errno=EINVAL;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(!multimon_owner_matches(window->owner_tgid,owner_tgid)){
		errno=EPERM;
		return -1;
	}
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].window_id==id)
			model->moves[index].active=false;
	*window=model->windows[--model->window_count];
	memset(&model->windows[model->window_count],0,sizeof(*window));
	multimon_bump(model);
	return 0;
}

int desktop_multimon_unregister_window(desktop_multimon*model,uint32_t id){
	return desktop_multimon_unregister_window_owned(model,id,0);
}

int desktop_multimon_get_window(
	const desktop_multimon*model,uint32_t id,desktop_multimon_window*window
){
	const desktop_multimon_window*found;
	if(!model||!window){errno=EINVAL;return -1;}
	found=multimon_window_const(model,id);
	if(!found){errno=ENOENT;return -1;}
	*window=*found;
	return 0;
}

int desktop_multimon_prepare_move_owned(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,pid_t owner_tgid,
	desktop_multimon_move*move
){
	desktop_multimon_window*window;
	const desktop_multimon_display*display;
	if(!model||!move){errno=EINVAL;return -1;}
	if(expected_revision!=model->revision){errno=ESTALE;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(!multimon_owner_matches(window->owner_tgid,owner_tgid)){errno=EPERM;return -1;}
	display=multimon_display_const(model,target_display);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(target_workspace>=display->workspace_count){errno=EINVAL;return -1;}
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].window_id==id){errno=EBUSY;return -1;}
	*move=(desktop_multimon_move){
		.token=model->next_token++,.revision=model->revision,.window_id=id,
		.source_display=window->display,.source_workspace=window->workspace,
		.target_display=target_display,.target_workspace=target_workspace,
		.owner_tgid=window->owner_tgid,.active=true,
	};
	if(!move->token)move->token=model->next_token++;
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(!model->moves[index].active){model->moves[index]=*move;return 0;}
	errno=EBUSY;
	return -1;
}

int desktop_multimon_prepare_move(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,desktop_multimon_move*move
){
	return desktop_multimon_prepare_move_owned(
		model,id,target_display,target_workspace,expected_revision,0,move
	);
}

static desktop_multimon_move*multimon_move_find(
	desktop_multimon*model,uint64_t token
){
	if(!model||!token)return NULL;
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].token==token)return &model->moves[index];
	return NULL;
}

int desktop_multimon_commit_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
){
	desktop_multimon_move*stored;
	desktop_multimon_window*window;
	const desktop_multimon_display*display;
	if(!model||!move||!move->active){errno=EINVAL;return -1;}
	stored=multimon_move_find(model,move->token);
	if(!stored){errno=ECANCELED;return -1;}
	if(!multimon_owner_matches(stored->owner_tgid,owner_tgid)){
		errno=EPERM;
		return -1;
	}
	if(stored->revision!=model->revision){stored->active=false;errno=ESTALE;return -1;}
	window=multimon_window(model,stored->window_id);
	display=multimon_display_const(model,stored->target_display);
	if(!window||!display||!display->present){stored->active=false;errno=ECANCELED;return -1;}
	if(window->display!=stored->source_display||window->workspace!=stored->source_workspace){
		stored->active=false;errno=ESTALE;return -1;
	}
	window->display=stored->target_display;
	window->workspace=stored->target_workspace;
	window->parked=false;
	window->generation++;
	if(!window->generation)window->generation=1;
	stored->active=false;
	*move=*stored;
	move->active=false;
	multimon_bump(model);
	return 0;
}

int desktop_multimon_commit_move(desktop_multimon*model,desktop_multimon_move*move){
	return desktop_multimon_commit_move_owned(model,move,0);
}

int desktop_multimon_abort_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
){
	desktop_multimon_move*stored;
	if(!model||!move||!move->active){errno=EINVAL;return -1;}
	stored=multimon_move_find(model,move->token);
	if(!stored){errno=ECANCELED;return -1;}
	if(!multimon_owner_matches(stored->owner_tgid,owner_tgid)){
		errno=EPERM;
		return -1;
	}
	stored->active=false;
	*move=*stored;
	move->active=false;
	return 0;
}

int desktop_multimon_abort_move(desktop_multimon*model,desktop_multimon_move*move){
	return desktop_multimon_abort_move_owned(model,move,0);
}
