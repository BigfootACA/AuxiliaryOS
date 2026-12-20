/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/gesture.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

#define WM_GESTURE_DEFAULT_EDGE_DP 24U
#define WM_GESTURE_DEFAULT_BOTTOM_DP 24U
#define WM_GESTURE_MIN_EDGE_DP 12U
#define WM_GESTURE_MAX_EDGE_DP 40U
#define WM_GESTURE_CANDIDATE_DP 8U
#define WM_GESTURE_RECENTS_HOLD_MS 350U
#define WM_GESTURE_RECENTS_RADIUS_DP 8U
#define WM_GESTURE_SECOND_FINGER_MS 80U
#define WM_GESTURE_REVEAL_MS 2000U

static uint32_t gesture_dp(uint32_t value,uint32_t dpi){
	uint64_t scaled;
	if(!dpi)dpi=SHELL_PREFS_DPI_DEFAULT;
	scaled=((uint64_t)value*dpi+SHELL_PREFS_DPI_DEFAULT/2U)/SHELL_PREFS_DPI_DEFAULT;
	return scaled>UINT32_MAX?UINT32_MAX:(uint32_t)scaled;
}

static uint32_t gesture_threshold(const wm_gesture_state*state){
	uint32_t base=64U;
	if(state->config.sensitivity==WM_GESTURE_SENSITIVITY_LOW)base=80U;
	else if(state->config.sensitivity==WM_GESTURE_SENSITIVITY_HIGH)base=48U;
	return gesture_dp(base,state->config.dpi);
}

static uint32_t gesture_edge(const wm_gesture_state*state){
	uint32_t edge=state->config.edge_width_dp;
	if(edge<WM_GESTURE_MIN_EDGE_DP)edge=WM_GESTURE_MIN_EDGE_DP;
	if(edge>WM_GESTURE_MAX_EDGE_DP)edge=WM_GESTURE_MAX_EDGE_DP;
	return gesture_dp(edge,state->config.dpi);
}

static uint32_t gesture_bottom(const wm_gesture_state*state){
	uint32_t bottom=state->config.bottom_height_dp?:WM_GESTURE_DEFAULT_BOTTOM_DP;
	return gesture_dp(bottom,state->config.dpi);
}

static int64_t gesture_delta(int64_t current,int64_t start){
	if(start<0&&current>INT64_MAX+start)return INT64_MAX;
	if(start>0&&current<INT64_MIN+start)return INT64_MIN;
	return current-start;
}

static uint64_t gesture_abs(int64_t value){
	if(value>=0)return (uint64_t)value;
	return (uint64_t)(-(value+1))+1U;
}

static bool gesture_config_valid(const wm_gesture_config*config){
	return config&&config->width&&config->height&&
		config->sensitivity<=WM_GESTURE_SENSITIVITY_HIGH&&
		config->nav<=SHELL_PREFS_NAV_GESTURES&&
		config->edge_width_dp>=WM_GESTURE_MIN_EDGE_DP&&
		config->edge_width_dp<=WM_GESTURE_MAX_EDGE_DP;
}

static bool gesture_inside(
	const wm_gesture_rect*rect,int64_t x,int64_t y
){
	uint64_t right,bottom;
	if(!rect||!rect->width||!rect->height||x<rect->x||y<rect->y)return false;
	if((uint64_t)rect->x>UINT64_MAX-rect->width||
		(uint64_t)rect->y>UINT64_MAX-rect->height)return false;
	right=(uint64_t)rect->x+rect->width;
	bottom=(uint64_t)rect->y+rect->height;
	return (uint64_t)x<right&&(uint64_t)y<bottom;
}

static bool gesture_excluded(const wm_gesture_state*state,int64_t x,int64_t y){
	for(size_t index=0;index<state->exclusion_count;index++)
		if(gesture_inside(&state->exclusions[index],x,y))return true;
	return false;
}

static bool gesture_edge_contact(
	const wm_gesture_state*state,bool bottom,int64_t y
){
	uint32_t tolerance=gesture_dp(WM_GESTURE_CANDIDATE_DP,state->config.dpi);
	uint64_t edge=bottom?gesture_bottom(state):gesture_edge(state);
	if(bottom){
		uint64_t boundary=state->config.height-edge;
		return y>=0&&(uint64_t)y+ tolerance>=boundary;
	}
	return y>=0&&(uint64_t)y<=edge+tolerance;
}

static bool gesture_contact_source_equal(
	const wm_gesture_contact*contact,const struct window_event*event
){
	return contact&&event&&
		contact->source_bustype==event->input.source_bustype&&
		contact->source_vendor==event->input.source_vendor&&
		contact->source_product==event->input.source_product&&
		contact->source_version==event->input.source_version&&
		contact->source_instance==event->input.source_instance&&
		contact->source_generation==event->input.source_generation;
}

static wm_gesture_contact*gesture_contact_for_event(
	wm_gesture_state*state,const struct window_event*event,bool create
){
	wm_gesture_contact*free_contact=NULL;
	if(!state||!event)return NULL;
	for(size_t index=0;index<2;index++){
		wm_gesture_contact*contact=&state->contacts[index];
		if(contact->active&&contact->slot==event->input.slot&&
			gesture_contact_source_equal(contact,event))return contact;
		if(!contact->active&&!free_contact)free_contact=contact;
	}
	if(!create||!free_contact)return NULL;
	memset(free_contact,0,sizeof(*free_contact));
	free_contact->slot=event->input.slot;
	free_contact->source_bustype=event->input.source_bustype;
	free_contact->source_vendor=event->input.source_vendor;
	free_contact->source_product=event->input.source_product;
	free_contact->source_version=event->input.source_version;
	free_contact->source_instance=event->input.source_instance;
	free_contact->source_generation=event->input.source_generation;
	return free_contact;
}

static wm_gesture_contact*gesture_other(
	wm_gesture_state*state,const wm_gesture_contact*contact
){
	for(size_t index=0;index<2;index++)
		if(state->contacts[index].active&&(&state->contacts[index]!=contact))
			return &state->contacts[index];
	return NULL;
}

static bool gesture_event_valid(const struct window_event*event){
	return event&&
		(event->type==WINDOW_EVENT_TOUCH_DOWN||
		event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP||
		event->type==WINDOW_EVENT_TOUCH_CANCEL)&&
		event->input.source_kind==WINDOW_INPUT_SOURCE_TOUCHSCREEN;
}

static void gesture_result(
	const wm_gesture_state*state,wm_gesture_result*result,
	enum wm_gesture_action action,uint32_t slot,uint32_t peer,uint32_t progress
){
	if(!result)return;
	*result=(wm_gesture_result){
		.action=action,.gesture=state->gesture,.revision=state->revision,.slot=slot,
		.exclusion_epoch=state->exclusion_epoch,
		.exclusion_revision=state->exclusion_revision,
		.edge=state->side_edge?
			(state->from_left?WINDOW_GESTURE_EDGE_LEFT:WINDOW_GESTURE_EDGE_RIGHT):
			state->top_edge?WINDOW_GESTURE_EDGE_TOP:
			state->bottom_edge?WINDOW_GESTURE_EDGE_BOTTOM:0,
		.peer_slot=peer,.progress_milli=progress,
	};
}

static bool gesture_reset_result(
	wm_gesture_state*state,wm_gesture_result*result
){
	bool cancel=state&&state->active&&state->side_edge;
	if(cancel)gesture_result(
		state,result,WM_GESTURE_BACK_CANCEL,state->primary_slot,0,0
	);
	wm_gesture_reset(state);
	return cancel;
}

void wm_gesture_config_default(
	wm_gesture_config*config,uint32_t width,uint32_t height,uint32_t dpi
){
	if(!config)return;
	*config=(wm_gesture_config){
		.width=width,.height=height,.dpi=dpi?:SHELL_PREFS_DPI_DEFAULT,
		.edge_width_dp=WM_GESTURE_DEFAULT_EDGE_DP,
		.bottom_height_dp=WM_GESTURE_DEFAULT_BOTTOM_DP,
		.sensitivity=WM_GESTURE_SENSITIVITY_MEDIUM,
		.nav=SHELL_PREFS_NAV_BUTTONS,.handle_visible=true,
	};
}

int wm_gesture_init(
	wm_gesture_state*state,const wm_gesture_config*config
){
	if(!state||!gesture_config_valid(config)){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	state->config=*config;
	if(!state->config.dpi)state->config.dpi=SHELL_PREFS_DPI_DEFAULT;
	state->revision=1;
	return 0;
}

int wm_gesture_set_config(
	wm_gesture_state*state,const wm_gesture_config*config
){
	if(!state||!gesture_config_valid(config)){errno=EINVAL;return -1;}
	state->config=*config;
	if(!state->config.dpi)state->config.dpi=SHELL_PREFS_DPI_DEFAULT;
	state->revision++;
	if(!state->revision)state->revision++;
	wm_gesture_reset(state);
	return 0;
}

int wm_gesture_set_exclusions(
	wm_gesture_state*state,const wm_gesture_rect*rects,size_t count,
	uint64_t epoch,uint64_t revision
){
	if(!state||count>WM_GESTURE_EXCLUSION_MAX||(count&&!rects)){
		errno=EINVAL;return -1;
	}
	for(size_t index=0;index<count;index++){
		const wm_gesture_rect*rect=&rects[index];
		if(!rect->width||!rect->height||rect->x<0||rect->y<0||
			(uint64_t)rect->x>state->config.width||
			(uint64_t)rect->y>state->config.height||
			rect->width>state->config.width-(uint64_t)rect->x||
			rect->height>state->config.height-(uint64_t)rect->y){
			errno=EINVAL;return -1;
		}
	}
	memset(state->exclusions,0,sizeof(state->exclusions));
	if(count)memcpy(state->exclusions,rects,count*sizeof(*rects));
	state->exclusion_count=count;
	if(!epoch||!revision){errno=EINVAL;return -1;}
	state->exclusion_epoch=epoch;
	state->exclusion_revision=revision;
	state->revision++;
	if(!state->revision)state->revision++;
	wm_gesture_reset(state);
	return 0;
}

void wm_gesture_reset(wm_gesture_state*state){
	if(!state)return;
	memset(state->contacts,0,sizeof(state->contacts));
	state->active=false;
	state->claimed=false;
	state->two_finger=false;
	state->top_edge=false;
	state->bottom_edge=false;
	state->side_edge=false;
	state->from_left=false;
	state->recents_armed=false;
	state->recents_since_ms=0;
	state->recents_x=0;
	state->recents_y=0;
	state->revealed=false;
	state->reveal_until_ms=0;
}

static void gesture_release_contacts(wm_gesture_state*state){
	memset(state->contacts,0,sizeof(state->contacts));
	state->active=false;
	state->claimed=false;
	state->two_finger=false;
	state->top_edge=false;
	state->bottom_edge=false;
	state->side_edge=false;
	state->from_left=false;
	state->recents_armed=false;
	state->recents_since_ms=0;
	state->recents_x=0;
	state->recents_y=0;
}

static bool gesture_is_revealed(wm_gesture_state*state,uint64_t now){
	if(!state->revealed)return false;
	if(now>state->reveal_until_ms){
		state->revealed=false;
		state->reveal_until_ms=0;
		return false;
	}
	return true;
}

int wm_gesture_feed(
	wm_gesture_state*state,const struct window_event*event,
	wm_gesture_result*result
){
	wm_gesture_contact*contact,*other;
	uint64_t now;
	int64_t dx,dy,in;
	uint32_t edge,bottom,threshold,candidate;
	bool revealed;
	if(!state||!event||!result){errno=EINVAL;return -1;}
	*result=(wm_gesture_result){0};
	if(state->config.nav!=SHELL_PREFS_NAV_GESTURES||!gesture_event_valid(event))return 0;
	now=event->input.timestamp_ms;
	if(event->type==WINDOW_EVENT_TOUCH_CANCEL){
		if(state->active&&state->side_edge)
			gesture_result(state,result,WM_GESTURE_BACK_CANCEL,state->primary_slot,0,0);
		gesture_release_contacts(state);
		return result->action!=WM_GESTURE_NONE;
	}
	if(event->input.global_x<0||event->input.global_y<0||
		(uint64_t)event->input.global_x>=state->config.width||
		(uint64_t)event->input.global_y>=state->config.height)return 0;
	if(state->revealed&&!gesture_is_revealed(state,now))state->revealed=false;
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		if(!state->active){
			edge=gesture_edge(state);
			bottom=gesture_bottom(state);
			if((uint64_t)event->input.global_y+bottom>=state->config.height)
				state->bottom_edge=true;
			else if(state->config.immersive&&
				(uint64_t)event->input.global_y<=edge)
				state->top_edge=true;
			else if(event->input.global_x<=(int64_t)edge||
				(uint64_t)event->input.global_x+edge>=state->config.width){
				state->side_edge=true;
				state->from_left=event->input.global_x<=(int64_t)edge;
			}else return 0;
			if(gesture_excluded(state,event->input.global_x,event->input.global_y)){
				wm_gesture_reset(state);return 0;
			}
			state->active=true;
			state->primary_slot=event->input.slot;
			state->gesture=++state->next_gesture;
			if(!state->gesture)state->gesture=++state->next_gesture;
			contact=gesture_contact_for_event(state,event,true);
			if(!contact){wm_gesture_reset(state);return 0;}
			contact->active=true;contact->x=contact->start_x=event->input.global_x;
			contact->y=contact->start_y=event->input.global_y;
			contact->down_ms=now;
			if(state->side_edge){
				gesture_result(state,result,WM_GESTURE_BACK_BEGIN,
					event->input.slot,0,0);
				return 1;
			}
			return 0;
		}
		contact=gesture_contact_for_event(state,event,true);
		if(!contact)return 0;
		if(gesture_excluded(state,event->input.global_x,event->input.global_y)){
			return gesture_reset_result(state,result)?1:0;
		}
		if(!state->two_finger&&
			((state->bottom_edge&&gesture_edge_contact(
				state,true,event->input.global_y))||
			(state->top_edge&&gesture_edge_contact(
				state,false,event->input.global_y))))
			state->two_finger=true;
		else if(state->active&&!contact->active){
			return gesture_reset_result(state,result)?1:0;
		}
		contact->active=true;contact->x=contact->start_x=event->input.global_x;
		contact->y=contact->start_y=event->input.global_y;contact->down_ms=now;
		return 0;
	}
	if(!state->active)return 0;
	contact=gesture_contact_for_event(state,event,false);
	if(!contact)return 0;
	contact->x=event->input.global_x;contact->y=event->input.global_y;
	dx=gesture_delta(contact->x,contact->start_x);
	dy=gesture_delta(contact->y,contact->start_y);
	if(gesture_excluded(state,contact->x,contact->y)){
		return gesture_reset_result(state,result)?1:0;
	}
	if(event->type==WINDOW_EVENT_TOUCH_MOTION){
		if(state->side_edge){
			dx=gesture_delta(contact->x,contact->start_x);
			dy=gesture_delta(contact->y,contact->start_y);
			in=state->from_left?dx:-dx;
			candidate=gesture_dp(WM_GESTURE_CANDIDATE_DP,state->config.dpi);
			if(in<0||gesture_abs(dy)>gesture_abs(in))return 0;
			if(!state->claimed&&in>=candidate)state->claimed=true;
			if(state->claimed){
				threshold=gesture_threshold(state);
				if(in>(int64_t)threshold)in=threshold;
				gesture_result(state,result,WM_GESTURE_BACK_PROGRESS,
					state->primary_slot,0,(uint32_t)(((uint64_t)in*1000U)/threshold));
				return 1;
			}
			return 0;
		}
		if(state->bottom_edge&&!state->two_finger){
			threshold=gesture_threshold(state);
			if(dy<0&&gesture_abs(dy)>=threshold&&
				gesture_abs(dx)*2U<=gesture_abs(dy)*3U){
				uint32_t radius=gesture_dp(
					WM_GESTURE_RECENTS_RADIUS_DP,state->config.dpi
				);
				if(!state->recents_armed){
					state->recents_armed=true;
					state->recents_since_ms=now;
					state->recents_x=contact->x;
					state->recents_y=contact->y;
				}else if(gesture_abs(contact->x-state->recents_x)>radius||
					gesture_abs(contact->y-state->recents_y)>radius){
					state->recents_since_ms=now;
					state->recents_x=contact->x;
					state->recents_y=contact->y;
				}
			}else state->recents_armed=false;
		}
		return 0;
	}
	if(event->type!=WINDOW_EVENT_TOUCH_UP)return 0;
	contact->active=false;
	other=gesture_other(state,contact);
	if(other)return 0;
	dx=gesture_delta(contact->x,contact->start_x);
	dy=gesture_delta(contact->y,contact->start_y);
	if(gesture_excluded(state,contact->x,contact->y)){
		return gesture_reset_result(state,result)?1:0;
	}
	revealed=gesture_is_revealed(state,now);
	threshold=gesture_threshold(state);
	if(state->side_edge){
		in=state->from_left?dx:-dx;
		threshold=gesture_threshold(state);
		if(state->claimed&&in>=(int64_t)threshold)
			gesture_result(state,result,WM_GESTURE_BACK_COMMIT,state->primary_slot,0,1000);
		else
			gesture_result(state,result,WM_GESTURE_BACK_CANCEL,state->primary_slot,0,0);
		gesture_release_contacts(state);
		return result->action!=WM_GESTURE_NONE;
	}
	if(state->config.immersive&&!revealed&&
		((state->bottom_edge&&dy<0)||(state->top_edge&&dy>0))&&
		gesture_abs(dy)>=threshold&&gesture_abs(dx)*2U<=gesture_abs(dy)*3U){
		state->revealed=true;state->reveal_until_ms=now+WM_GESTURE_REVEAL_MS;
		gesture_result(state,result,WM_GESTURE_REVEAL,state->primary_slot,0,1000);
		gesture_release_contacts(state);
		return 1;
	}
	if(state->two_finger){
		other=&state->contacts[0]==contact?&state->contacts[1]:&state->contacts[0];
		if(state->bottom_edge&&dy<0&&
			gesture_delta(other->y,other->start_y)<0&&
			gesture_abs(dy)>gesture_threshold(state)&&
			gesture_abs(gesture_delta(other->y,other->start_y))>gesture_threshold(state))
			gesture_result(state,result,WM_GESTURE_SPLIT,state->primary_slot,other->slot,1000);
		else if(state->top_edge&&dx&&
			gesture_abs(dx)>gesture_threshold(state)&&
			((dx>0)==(gesture_delta(other->x,other->start_x)>0)))
			gesture_result(state,result,WM_GESTURE_FLOAT,state->primary_slot,other->slot,1000);
		gesture_release_contacts(state);
		return result->action!=WM_GESTURE_NONE;
	}
	if(state->bottom_edge){
		if(dy<0&&gesture_abs(dy)>=threshold&&
			gesture_abs(dx)*2U<=gesture_abs(dy)*3U){
			if(state->recents_armed&&now>=state->recents_since_ms&&
				now-state->recents_since_ms>=WM_GESTURE_RECENTS_HOLD_MS&&
				gesture_abs(contact->x-state->recents_x)<=
					gesture_dp(WM_GESTURE_RECENTS_RADIUS_DP,state->config.dpi)&&
				gesture_abs(contact->y-state->recents_y)<=
					gesture_dp(WM_GESTURE_RECENTS_RADIUS_DP,state->config.dpi))
				gesture_result(state,result,WM_GESTURE_RECENTS,state->primary_slot,0,1000);
			else gesture_result(state,result,WM_GESTURE_HOME,state->primary_slot,0,1000);
		}else if(gesture_abs(dx)>=threshold&&gesture_abs(dy)*2U<=gesture_abs(dx)*3U)
			gesture_result(state,result,dx>0?WM_GESTURE_QUICK_PREVIOUS:WM_GESTURE_QUICK_NEXT,
				state->primary_slot,0,1000);
	}
	gesture_release_contacts(state);
	return result->action!=WM_GESTURE_NONE;
}

static double pinch_sqrt(double v)
{
	double x;

	if (v <= 0.0)
		return 0.0;
	x = v;
	for (unsigned i = 0; i < 16; i++)
		x = 0.5 * (x + v / x);
	return x;
}

static double pinch_distance(const gui_pinch_state *s)
{
	double dx = (double)(s->contacts[1].x - s->contacts[0].x);
	double dy = (double)(s->contacts[1].y - s->contacts[0].y);

	return pinch_sqrt(dx * dx + dy * dy);
}

void gui_pinch_init(gui_pinch_state *state)
{
	if (state)
		memset(state, 0, sizeof(*state));
}

void gui_pinch_reset(gui_pinch_state *state)
{
	gui_pinch_init(state);
}

bool gui_pinch_feed(
	struct gui_pinch_state *state, const struct window_event *event,
	struct gui_pinch_result *result
)
{
	gui_pinch_contact *slot = NULL;
	bool two_down;

	if (result)
		*result = (struct gui_pinch_result) {
			.phase = GUI_PINCH_NONE,
			.scale = 1.0,
			.delta_scale = 1.0,
		};
	if (!state || !event)
		return false;
	if (event->type == WINDOW_EVENT_TOUCH_CANCEL) {
		bool was_active = state->active;

		gui_pinch_reset(state);
		if (was_active && result)
			result->phase = GUI_PINCH_END;
		return was_active;
	}
	if (event->type != WINDOW_EVENT_TOUCH_DOWN &&
	    event->type != WINDOW_EVENT_TOUCH_MOTION &&
	    event->type != WINDOW_EVENT_TOUCH_UP)
		return false;

	for (size_t i = 0; i < 2; i++) {
		if (state->contacts[i].active &&
		    state->contacts[i].slot == event->input.slot) {
			slot = &state->contacts[i];
			break;
		}
	}
	if (event->type == WINDOW_EVENT_TOUCH_DOWN) {
		if (!slot) {
			for (size_t i = 0; i < 2; i++) {
				if (!state->contacts[i].active) {
					slot = &state->contacts[i];
					break;
				}
			}
		}
		if (!slot)
			return state->active;
		slot->active = true;
		slot->slot = event->input.slot;
		slot->x = event->input.local_x;
		slot->y = event->input.local_y;
		if (state->contacts[0].active && state->contacts[1].active) {
			double dist = pinch_distance(state);
			int64_t cx = (state->contacts[0].x +
				      state->contacts[1].x) / 2;
			int64_t cy = (state->contacts[0].y +
				      state->contacts[1].y) / 2;

			if (dist < 1.0)
				dist = 1.0;
			state->active = true;
			state->start_distance = dist;
			state->last_distance = dist;
			state->last_center_x = cx;
			state->last_center_y = cy;
			if (result) {
				result->phase = GUI_PINCH_BEGIN;
				result->scale = 1.0;
				result->delta_scale = 1.0;
				result->center_x = cx;
				result->center_y = cy;
			}
			return true;
		}
		return false;
	}
	if (event->type == WINDOW_EVENT_TOUCH_UP) {
		bool was_active = state->active;

		if (slot)
			slot->active = false;
		if (was_active) {
			state->active = false;
			if (result) {
				result->phase = GUI_PINCH_END;
				result->center_x = state->last_center_x;
				result->center_y = state->last_center_y;
			}
			return true;
		}
		return false;
	}
	if (!slot)
		return state->active;
	slot->x = event->input.local_x;
	slot->y = event->input.local_y;
	two_down = state->contacts[0].active && state->contacts[1].active;
	if (!state->active || !two_down)
		return false;
	{
		double dist = pinch_distance(state);
		int64_t cx = (state->contacts[0].x + state->contacts[1].x) / 2;
		int64_t cy = (state->contacts[0].y + state->contacts[1].y) / 2;
		double scale, dscale;

		if (dist < 1.0)
			dist = 1.0;
		scale = dist / state->start_distance;
		dscale = dist / state->last_distance;
		if (result) {
			result->phase = GUI_PINCH_UPDATE;
			result->scale = scale;
			result->delta_scale = dscale;
			result->center_x = cx;
			result->center_y = cy;
			result->delta_x = cx - state->last_center_x;
			result->delta_y = cy - state->last_center_y;
		}
		state->last_distance = dist;
		state->last_center_x = cx;
		state->last_center_y = cy;
	}
	return true;
}
