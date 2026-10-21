/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>

#define WINDOW_CLIENT_HIGH_OUTPUT_INDEX 49U

typedef struct window_mock window_mock;

struct window_mock{
	char path[32];
	int open_flags;
	unsigned open_count;
	unsigned close_count;
	unsigned map_count;
	unsigned map_attempt_count;
	unsigned unmap_count;
	size_t mapped_length;
	char sequence[32];
	size_t sequence_length;
	uint8_t pixels[65536];
	struct window_ioctl_info info;
	unsigned long last_action;
	struct window_ioctl_value last_value;
	struct window_ioctl_damage last_damage;
	struct window_ioctl_border last_border;
	struct window_ioctl_position last_position;
	struct window_ioctl_desktop last_desktop;
	struct window_ioctl_manager_action last_manager_action;
	struct window_ioctl_manager_snapshot last_manager_snapshot;
	char title[WINDOW_TITLE_MAX];
	uint8_t clipboard[128];
	size_t clipboard_length;
	uint64_t clipboard_generation;
	uint64_t next_frame;
	bool created;
	bool manager;
	bool accessibility_owner;
	bool clipboard_owned;
	struct window_accessibility_node accessibility_nodes[4];
	char accessibility_text[128];
	size_t accessibility_node_count;
	size_t accessibility_text_length;
	uint64_t accessibility_generation;
	uint64_t accessibility_snapshot_generation;
	struct window_ioctl_accessibility_action last_accessibility_action;
	bool fail_resize;
	bool fail_damage;
	bool resize_before_map;
	bool resize_before_damage;
	uint8_t event_bytes[sizeof(struct window_event)];
	size_t event_offset;
	size_t event_limit;
	bool read_interrupt;
	bool read_pause;
	bool read_paused;
};

static window_mock mock;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void mock_sequence(window_mock*state,char operation){
	if(state->sequence_length+1>=sizeof(state->sequence))return;
	state->sequence[state->sequence_length++]=operation;
	state->sequence[state->sequence_length]='\0';
}

static void mock_info(window_mock*state,uint32_t width,uint32_t height){
	uint64_t size=(uint64_t)width*height*4;
	state->info=(struct window_ioctl_info){
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_CREATE_VISIBLE,
		.id=17,
		.desktop_id=WINDOW_UAPI_DESKTOP_DEFAULT,
		.width=width,
		.height=height,
		.frame_width=width,
		.frame_height=height,
		.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,
		.stride=(uint64_t)width*4,
		.buffer_size=size,
		.map_size=(size+4095)&~UINT64_C(4095),
		.generation=1,
	};
}

static int mock_open(void*opaque,const char*path,int flags){
	window_mock*state=opaque;
	state->open_count++,state->open_flags=flags;
	strncpy(state->path,path,sizeof(state->path)-1);
	return 9;
}

static int mock_close(void*opaque,int fd){
	window_mock*state=opaque;
	if(fd!=9){errno=EBADF;return -1;}
	state->close_count++;
	return 0;
}

static int mock_create(window_mock*state,struct window_ioctl_create*request){
	if(request->version!=WINDOW_ABI_VERSION){errno=EINVAL;return -1;}
	state->created=true,request->id=17;
	mock_info(state,request->width,request->height);
	state->info.x=request->x,state->info.y=request->y;
	state->info.border_width=request->border_width;
	state->info.border_argb=request->border_argb;
	state->info.opacity=request->opacity;
	state->info.flags=request->flags;
	return 0;
}

static int mock_resize(window_mock*state,struct window_ioctl_resize*request){
	mock_sequence(state,'R');
	if(state->fail_resize){state->fail_resize=false;errno=ENOMEM;return -1;}
	mock_info(state,request->width,request->height);
	return 0;
}

static int mock_desktop(
	window_mock*state,unsigned long action,struct window_ioctl_desktop*desktop
){
	state->last_desktop=*desktop;
	if(action==WINDOW_IOC_DESKTOP_CREATE){
		desktop->id=desktop->id==WINDOW_UAPI_ID_AUTO?7:desktop->id;
		desktop->generation=3,desktop->active=0;
	}else if(action==WINDOW_IOC_DESKTOP_GET){
		if(desktop->flags&WINDOW_DESKTOP_QUERY_BY_INDEX){
			static const uint32_t ids[]={0,7,42};
			if(desktop->id>=ARRAY_SIZE(ids)){errno=ENOENT;return -1;}
			desktop->id=ids[desktop->id];
		}
		desktop->window_count=2,desktop->generation=4,desktop->active=1;
	}
	return 0;
}

static int mock_clipboard_set(
	window_mock*state,struct window_ioctl_clipboard_set*request
){
	if(request->version!=WINDOW_ABI_VERSION||request->selection!=WINDOW_SELECTION_CLIPBOARD||
		request->format!=WINDOW_CLIPBOARD_FORMAT_UTF8||request->flags||request->generation||
		request->length>sizeof(state->clipboard)||(request->length&&!request->data)){
		errno=EINVAL;
		return -1;
	}
	if(request->length)memcpy(
		state->clipboard,(const void*)(uintptr_t)request->data,(size_t)request->length
	);
	state->clipboard_length=(size_t)request->length;
	state->clipboard_owned=true;
	state->clipboard_generation++;
	if(!state->clipboard_generation)state->clipboard_generation++;
	request->generation=state->clipboard_generation;
	return 0;
}

static int mock_clipboard_query(
	window_mock*state,struct window_ioctl_clipboard_status*status
){
	*status=(struct window_ioctl_clipboard_status){
		.version=WINDOW_ABI_VERSION,
		.selection=WINDOW_SELECTION_CLIPBOARD,
		.format=state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE,
		.generation=state->clipboard_generation,
		.length=state->clipboard_length,
		.owner_window_id=state->clipboard_owned?17:WINDOW_UAPI_ID_AUTO,
		.owner_pid=state->clipboard_owned?123:0,
	};
	if(state->clipboard_owned)status->flags=WINDOW_CLIPBOARD_STATUS_OWNED;
	return 0;
}

static int mock_clipboard_read(
	window_mock*state,struct window_ioctl_clipboard_read*request
){
	uint64_t expected=request->generation;
	size_t copied;
	request->format=state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE;
	request->generation=state->clipboard_generation;
	request->length=state->clipboard_length;
	request->copied=0;
	if(!state->clipboard_owned){errno=ENODATA;return -1;}
	if(expected&&expected!=state->clipboard_generation){errno=EAGAIN;return -1;}
	if(!request->capacity)return 0;
	if(request->capacity<state->clipboard_length&&!(request->flags&WINDOW_CLIPBOARD_READ_TRUNCATE)){
		errno=ENOSPC;
		return -1;
	}
	copied=request->capacity<state->clipboard_length?(size_t)request->capacity:state->clipboard_length;
	if(copied)memcpy((void*)(uintptr_t)request->data,state->clipboard,copied);
	request->copied=copied;
	return 0;
}

static int mock_accessibility_set(
	window_mock*state,struct window_ioctl_accessibility_set*request
){
	if(request->version!=WINDOW_ABI_VERSION||request->node_count>4||
		request->text_length>sizeof(state->accessibility_text)){errno=EINVAL;return -1;}
	if(request->node_count)memcpy(
		state->accessibility_nodes,(const void*)(uintptr_t)request->nodes,
		request->node_count*sizeof(state->accessibility_nodes[0])
	);
	if(request->text_length)memcpy(
		state->accessibility_text,(const void*)(uintptr_t)request->text,request->text_length
	);
	state->accessibility_node_count=request->node_count;
	state->accessibility_text_length=request->text_length;
	state->accessibility_snapshot_generation++;
	if(!state->accessibility_snapshot_generation)state->accessibility_snapshot_generation++;
	state->accessibility_generation++;
	if(!state->accessibility_generation)state->accessibility_generation++;
	request->generation=state->accessibility_snapshot_generation;
	return 0;
}

static int mock_accessibility_window(
	window_mock*state,struct window_ioctl_accessibility_window*request
){
	bool by_id=(request->flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0;
	if(request->version!=WINDOW_ABI_VERSION||(!by_id&&request->index>0)||
		(by_id&&request->id!=17)){errno=ENOENT;return -1;}
	if(request->generation&&request->generation!=state->accessibility_generation){errno=EAGAIN;return -1;}
	request->index=0,request->id=17,request->owner_pid=123;
	request->generation=state->accessibility_generation;
	request->snapshot_generation=state->accessibility_snapshot_generation;
	request->node_count=state->accessibility_node_count;
	request->text_length=state->accessibility_text_length;
	return 0;
}

static int mock_accessibility_read(
	window_mock*state,struct window_ioctl_accessibility_read*request
){
	bool by_id=(request->flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0;
	uint64_t expected=request->generation;
	if(request->version!=WINDOW_ABI_VERSION||!by_id||request->id!=17){errno=ENOENT;return -1;}
	request->node_count=state->accessibility_node_count;
	request->text_length=state->accessibility_text_length;
	request->generation=state->accessibility_snapshot_generation;
	if(expected!=state->accessibility_snapshot_generation){errno=EAGAIN;return -1;}
	if(request->node_capacity<request->node_count||request->text_capacity<request->text_length){
		errno=ENOSPC;
		return -1;
	}
	if(request->node_count)memcpy(
		(void*)(uintptr_t)request->nodes,state->accessibility_nodes,
		request->node_count*sizeof(state->accessibility_nodes[0])
	);
	if(request->text_length)memcpy(
		(void*)(uintptr_t)request->text,state->accessibility_text,request->text_length
	);
	return 0;
}

static int mock_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	window_mock*state=opaque;
	if(fd!=9){errno=EBADF;return -1;}
	state->last_action=action;
	switch(action){
		case WINDOW_IOC_GET_CAPS:
			*(struct window_ioctl_caps*)value=(struct window_ioctl_caps){
				.version=WINDOW_ABI_VERSION,
				.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
						WINDOW_FEATURE_BORDER|WINDOW_FEATURE_OPACITY|WINDOW_FEATURE_RESTACK|
						WINDOW_FEATURE_DESKTOPS|WINDOW_FEATURE_TITLE|WINDOW_FEATURE_MANAGER|
						WINDOW_FEATURE_CLIPBOARD|WINDOW_FEATURE_ACCESSIBILITY|
						WINDOW_FEATURE_MANAGER_SNAPSHOT|WINDOW_FEATURE_MANAGER_CAPTURE|
						WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
				.output_index=WINDOW_CLIENT_HIGH_OUTPUT_INDEX,
				.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
				.width=1920,
				.height=1080,
				.preferred_format=WINDOW_FORMAT_ARGB8888,
			};
		return 0;
	case WINDOW_IOC_CREATE:return mock_create(state,value);
	case WINDOW_IOC_DESTROY:mock_sequence(state,'D');state->created=false;return 0;
	case WINDOW_IOC_GET_INFO:
		if(!state->created){errno=ENODEV;return -1;}
		*(struct window_ioctl_info*)value=state->info;
		return 0;
	case WINDOW_IOC_MOVE:
		state->last_position=*(struct window_ioctl_position*)value;
		state->info.x=state->last_position.x,state->info.y=state->last_position.y;
		return 0;
	case WINDOW_IOC_RESIZE:return mock_resize(state,value);
	case WINDOW_IOC_SET_BORDER:
		state->last_border=*(struct window_ioctl_border*)value;
		state->info.border_width=state->last_border.width;
		state->info.border_argb=state->last_border.argb;
		return 0;
	case WINDOW_IOC_SET_VISIBLE:
	case WINDOW_IOC_SET_OPACITY:
	case WINDOW_IOC_RESTACK:
		state->last_value=*(struct window_ioctl_value*)value;
		return 0;
	case WINDOW_IOC_DAMAGE:
		state->last_damage=*(struct window_ioctl_damage*)value;
		if(state->resize_before_damage){
			state->resize_before_damage=false;
			mock_info(state,512,6);
			errno=EINVAL;
			return -1;
		}
		if(state->fail_damage){
			state->fail_damage=false;
			errno=EINVAL;
			return -1;
		}
		return 0;
	case WINDOW_IOC_PRESENT:
		((struct window_ioctl_present*)value)->frame=++state->next_frame;
		return 0;
	case WINDOW_IOC_DESKTOP_CREATE:
	case WINDOW_IOC_DESKTOP_DESTROY:
	case WINDOW_IOC_DESKTOP_GET:
	case WINDOW_IOC_DESKTOP_ACTIVATE:
		case WINDOW_IOC_SET_DESKTOP:return mock_desktop(state,action,value);
		case WINDOW_IOC_SET_TITLE:
			strncpy(state->title,((struct window_ioctl_title*)value)->title,sizeof(state->title)-1);
			return 0;
		case WINDOW_IOC_MANAGER_CLAIM:{
			struct window_ioctl_manager*manager=value;
			state->manager=true;
			*manager=(struct window_ioctl_manager){
				.version=WINDOW_ABI_VERSION,
				.flags=WINDOW_MANAGER_CLAIMED,
				.generation=12,
				.window_count=3,
				.focused_id=19,
			};
			return 0;
		}
		case WINDOW_IOC_MANAGER_RELEASE:state->manager=false;return 0;
		case WINDOW_IOC_MANAGER_STATUS:
			*(struct window_ioctl_manager*)value=(struct window_ioctl_manager){
				.version=WINDOW_ABI_VERSION,
				.flags=state->manager?WINDOW_MANAGER_CLAIMED:0,
				.generation=13,
				.window_count=3,
				.focused_id=19,
			};
			return 0;
		case WINDOW_IOC_MANAGER_WINDOW:{
			struct window_ioctl_window*window=value;
			bool by_id=(window->flags&WINDOW_QUERY_BY_ID)!=0;
			*window=(struct window_ioctl_window){
				.version=WINDOW_ABI_VERSION,
				.flags=WINDOW_STATE_VISIBLE,
				.index=by_id?2:window->index,
				.id=by_id?window->id:41,
				.desktop_id=7,
				.owner_pid=123,
				.width=800,
				.height=600,
				.x=20,
				.y=30,
				.generation=13,
			};
			strcpy(window->title,"Editor");
			return 0;
		}
			case WINDOW_IOC_MANAGER_ACTION:
				state->last_manager_action=*(struct window_ioctl_manager_action*)value;
				return 0;
			case WINDOW_IOC_MANAGER_SNAPSHOT:{
				struct window_ioctl_manager_snapshot*snapshot=value;
				size_t size=(size_t)snapshot->width*snapshot->height*4U;
				state->last_manager_snapshot=*snapshot;
				if(snapshot->format!=WINDOW_FORMAT_BGRA8888||snapshot->capacity<size){errno=EINVAL;return -1;}
				memset((void*)(uintptr_t)snapshot->data,0x5a,size);
				snapshot->stride=snapshot->width*4U;
				snapshot->copied=size;
				snapshot->frame=91;
				snapshot->generation=13;
				return 0;
			}
			case WINDOW_IOC_MANAGER_CAPTURE:{
				/* A 3x2 output whose rows are padded to 16 bytes. */
				struct window_ioctl_manager_capture*capture=value;
				if(capture->format!=WINDOW_FORMAT_BGRA8888){errno=ENOTSUP;return -1;}
				capture->width=3;
				capture->height=2;
				capture->stride=16;
				if(!capture->data)return 0;
				if(capture->capacity<32U){errno=ENOSPC;return -1;}
				memset((void*)(uintptr_t)capture->data,0x6b,32);
				capture->copied=32;
				return 0;
			}
			case WINDOW_IOC_CLIPBOARD_SET:return mock_clipboard_set(state,value);
			case WINDOW_IOC_CLIPBOARD_QUERY:return mock_clipboard_query(state,value);
			case WINDOW_IOC_CLIPBOARD_READ:return mock_clipboard_read(state,value);
			case WINDOW_IOC_ACCESSIBILITY_SET:return mock_accessibility_set(state,value);
			case WINDOW_IOC_ACCESSIBILITY_CLAIM:{
				struct window_ioctl_accessibility_owner*owner=value;
				state->accessibility_owner=true;
				*owner=(struct window_ioctl_accessibility_owner){
					.version=WINDOW_ABI_VERSION,
					.flags=WINDOW_ACCESSIBILITY_OWNER_CLAIMED,
					.generation=state->accessibility_generation,
					.window_count=1,
				};
				return 0;
			}
			case WINDOW_IOC_ACCESSIBILITY_RELEASE:state->accessibility_owner=false;return 0;
			case WINDOW_IOC_ACCESSIBILITY_STATUS:{
				struct window_ioctl_accessibility_owner*owner=value;
				*owner=(struct window_ioctl_accessibility_owner){
					.version=WINDOW_ABI_VERSION,
					.flags=state->accessibility_owner?WINDOW_ACCESSIBILITY_OWNER_CLAIMED:0,
					.generation=state->accessibility_generation,
					.window_count=1,
				};
				return 0;
			}
			case WINDOW_IOC_ACCESSIBILITY_WINDOW:return mock_accessibility_window(state,value);
			case WINDOW_IOC_ACCESSIBILITY_READ:return mock_accessibility_read(state,value);
			case WINDOW_IOC_ACCESSIBILITY_ACTION:
				state->last_accessibility_action=*(struct window_ioctl_accessibility_action*)value;
				return 0;
		default:errno=ENOTTY;return -1;
	}
}

static void*mock_map(void*opaque,int fd,size_t length){
	window_mock*state=opaque;
	state->map_attempt_count++;
	if(state->resize_before_map){
		state->resize_before_map=false;
		mock_info(state,512,8);
	}
	if(fd!=9||length!=state->info.map_size||length>sizeof(state->pixels)){
		errno=EINVAL;
		return MAP_FAILED;
	}
	state->map_count++;
	state->mapped_length=length;
	mock_sequence(state,'M');
	return state->pixels;
}

static int mock_unmap(void*opaque,void*address,size_t length){
	window_mock*state=opaque;
	if(address!=state->pixels||length!=state->mapped_length){errno=EINVAL;return -1;}
	state->unmap_count++;
	state->mapped_length=0;
	mock_sequence(state,'U');
	return 0;
}

static ssize_t mock_read(void*opaque,int fd,void*buffer,size_t length){
	window_mock*state=opaque;
	size_t available,done;
	if(fd!=9){errno=EBADF;return -1;}
	if(state->read_interrupt){state->read_interrupt=false;errno=EINTR;return -1;}
	if(state->read_paused){state->read_paused=false;errno=EAGAIN;return -1;}
	if(state->event_offset>=sizeof(struct window_event)){errno=EAGAIN;return -1;}
	available=sizeof(struct window_event)-state->event_offset;
	done=length<available?length:available;
	if(state->event_limit&&done>state->event_limit)done=state->event_limit;
	memcpy(buffer,state->event_bytes+state->event_offset,done);
	state->event_offset+=done;
	if(state->read_pause){state->read_pause=false,state->read_paused=true;}
	return (ssize_t)done;
}

static int mock_wait(void*opaque,int fd,int timeout_ms){
	window_mock*state=opaque;
	(void)timeout_ms;
	if(fd!=9){errno=EBADF;return -1;}
	return state->event_offset<sizeof(struct window_event)?1:0;
}

static const gui_window_client_ops mock_ops={
	.open=mock_open,
	.close=mock_close,
	.ioctl=mock_ioctl,
	.map=mock_map,
	.unmap=mock_unmap,
	.read=mock_read,
	.wait=mock_wait,
};

static void mock_event(const struct window_event*event,size_t limit,bool interrupt,bool pause){
	memcpy(mock.event_bytes,event,sizeof(*event));
	mock.event_offset=0,mock.event_limit=limit;
	mock.read_interrupt=interrupt,mock.read_pause=pause,mock.read_paused=false;
}

static void test_open_create(gui_window_client*client){
	gui_window_create_options options={
		.flags=WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_KEYBOARD_FOCUS,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=20,
		.y=30,
		.width=16,
		.height=8,
		.border_width=2,
		.format=WINDOW_FORMAT_ARGB8888,
		.border_argb=0xff102030,
		.opacity=220,
		.cookie=11,
	};
	uint32_t id=0;
	unsigned opens=mock.open_count;
	errno=0;
	check(gui_window_client_open(client,UINT32_MAX,true)<0&&errno==ERANGE&&mock.open_count==opens,
		"window client reserves the all-ones output index as an internal sentinel");
	check(gui_window_client_open(client,WINDOW_CLIENT_HIGH_OUTPUT_INDEX,true)==0&&mock.open_count==opens+1&&
		!strcmp(mock.path,"/dev/window49")&&(mock.open_flags&O_NONBLOCK)&&
		client->caps_valid&&client->caps.output_index==WINDOW_CLIENT_HIGH_OUTPUT_INDEX,
		"window client opens a nonblocking high-index output and validates capabilities");
	check(gui_window_client_create(client,&options,&id)==0&&id==17&&
		client->created&&client->info_valid&&client->info.width==16&&
		client->info.flags==(WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_KEYBOARD_FOCUS),
		"window client creates a surface and caches authoritative info");
	check(gui_window_client_map(client)==0&&gui_window_client_pixels(client)==mock.pixels&&
		gui_window_client_mapping_size(client)==4096,
		"window client maps the complete page-rounded staging buffer");
}

static void test_resize(gui_window_client*client){
	size_t old_size=client->mapping_size;
	unsigned attempts;
	mock.sequence_length=0,mock.sequence[0]='\0',mock.fail_resize=true;
	errno=0;
	check(gui_window_client_resize(client,32,8,21)<0&&errno==ENOMEM&&
		!strcmp(mock.sequence,"URM")&&client->mapping==mock.pixels&&
		client->mapping_size==old_size,
		"failed resize restores the previous mapping after unmap");
	mock.sequence_length=0,mock.sequence[0]='\0';
	check(gui_window_client_resize(client,1024,8,22)==0&&
		!strcmp(mock.sequence,"URM")&&client->info.width==1024&&
		client->mapping_size==32768,
		"successful resize unmaps, refreshes info, and maps the new size");
	mock.sequence_length=0,mock.sequence[0]='\0';
	check(gui_window_client_remap(client)==0&&!strcmp(mock.sequence,"UM")&&
		client->mapping_size==32768,"explicit remap replaces the active mapping");
	check(gui_window_client_unmap(client)==0,"external resize race fixture releases the current mapping");
	attempts=mock.map_attempt_count;
	mock.resize_before_map=true;
	check(gui_window_client_map(client)==0&&mock.map_attempt_count==attempts+2&&
		client->info.width==512&&client->mapping_size==16384,
		"mapping refreshes stale geometry when an external resize wins the mmap race");
}

static void test_controls(gui_window_client*client){
	uint64_t frame=0;
	struct window_ioctl_desktop desktop;
	check(gui_window_client_damage(client,&(gui_rect){2,3,4,5},31)==0&&
		mock.last_damage.x==2&&mock.last_damage.y==3&&mock.last_damage.width==4&&
		mock.last_damage.height==5&&mock.last_damage.cookie==31,
		"damage wrapper sends a bounded rectangle and cookie");
	check(gui_window_client_present(client,true,32,&frame)==0&&frame==1,
		"present returns the compositor frame number");
	check(gui_window_client_move(client,-5,9,33)==0&&mock.last_position.x==-5&&
		mock.last_position.y==9&&mock.last_position.cookie==33,
		"move wrapper preserves signed coordinates and cookie");
	check(gui_window_client_set_border(client,3,0xff445566,34)==0&&
		mock.last_border.width==3&&mock.last_border.argb==0xff445566,
		"border wrapper forwards width and ARGB color");
	check(gui_window_client_set_visible(client,false,35)==0&&
		mock.last_action==WINDOW_IOC_SET_VISIBLE&&!mock.last_value.value,
		"visibility wrapper forwards a boolean value");
	check(gui_window_client_set_opacity(client,127,36)==0&&
		mock.last_action==WINDOW_IOC_SET_OPACITY&&mock.last_value.value==127,
		"opacity wrapper forwards the complete 8-bit range");
	check(gui_window_client_restack(client,WINDOW_RESTACK_RAISE,37)==0&&
		mock.last_action==WINDOW_IOC_RESTACK&&mock.last_value.value==WINDOW_RESTACK_RAISE,
		"restack wrapper validates and forwards its operation");
	check(gui_window_client_desktop_create(client,WINDOW_UAPI_ID_AUTO,&desktop)==0&&desktop.id==7&&
		gui_window_client_desktop_get(client,desktop.id,&desktop)==0&&desktop.window_count==2&&desktop.active,
		"desktop create and query return versioned desktop state");
	check(gui_window_client_desktop_get_index(client,2,&desktop)==0&&desktop.id==42&&
		mock.last_desktop.flags==WINDOW_DESKTOP_QUERY_BY_INDEX&&mock.last_desktop.id==2,
		"desktop index query returns the enumerated desktop identifier");
	check(gui_window_client_desktop_get_index(client,3,&desktop)<0&&errno==ENOENT,
		"desktop index query reports the end of the compositor registry");
	check(gui_window_client_desktop_activate(client,desktop.id)==0&&
		gui_window_client_set_desktop(client,desktop.id)==0&&
		gui_window_client_desktop_destroy(client,desktop.id)==0,
		"desktop activation, window assignment, and destruction are wrapped");
}

static void test_external_resize_after_map(gui_window_client*client){
	uint64_t frame=0;
	uint64_t frames=mock.next_frame;
	unsigned unmaps=mock.unmap_count;
	mock.fail_damage=true;
	errno=0;
	check(gui_window_client_damage(client,&(gui_rect){0,0,512,8},29)<0&&
		errno==EINVAL&&!client->mapping_stale,
		"damage preserves EINVAL when the authoritative buffer is unchanged");
	mock.resize_before_damage=true;
	errno=0;
	check(gui_window_client_damage(client,&(gui_rect){0,0,512,8},30)<0&&
		errno==EAGAIN&&client->mapping_stale,
		"damage reports an external resize that replaced an already mapped buffer");
	errno=0;
	check(gui_window_client_present(client,false,30,&frame)<0&&errno==EAGAIN&&
		mock.next_frame==frames,
		"present never submits a buffer made stale by an external resize");
	check(gui_window_client_remap(client)==0&&mock.unmap_count==unmaps+1&&
		!client->mapping_stale&&client->info.height==6&&client->mapping_size==12288,
		"remapping adopts the replacement buffer after an external resize");
}

static void test_clipboard(gui_window_client*client){
	static const char text[]="clipboard \xe2\x82\xac";
	struct window_ioctl_clipboard_status status;
	struct window_ioctl_clipboard_read read;
	char truncated[5]={0};
	char complete[sizeof(text)]={0};
	char unchanged[4]={'k','e','e','p'};
	uint64_t generation=0;
	check(
		gui_window_client_clipboard_set_text(client,text,sizeof(text)-1,&generation)==0&&generation==2&&
		gui_window_client_clipboard_query(client,&status)==0&&
		status.flags==WINDOW_CLIPBOARD_STATUS_OWNED&&status.format==WINDOW_CLIPBOARD_FORMAT_UTF8&&
		status.generation==generation&&status.length==sizeof(text)-1&&
		status.owner_window_id==17&&status.owner_pid==123,
		"clipboard wrappers set UTF-8 text and return authoritative ownership metadata"
	);
	check(
		gui_window_client_clipboard_read_text(client,0,NULL,0,false,&read)==0&&
		read.generation==generation&&read.length==sizeof(text)-1&&!read.copied,
		"clipboard read wrapper supports a zero-capacity metadata probe"
	);
	errno=0;
	check(
		gui_window_client_clipboard_read_text(
			client,generation,unchanged,sizeof(unchanged),false,&read
		)<0&&errno==ENOSPC&&!read.copied&&!memcmp(unchanged,"keep",sizeof(unchanged)),
		"clipboard read wrapper preserves the destination on an unrequested truncation"
	);
	check(
		gui_window_client_clipboard_read_text(
			client,generation,truncated,sizeof(truncated),true,&read
		)==0&&read.copied==sizeof(truncated)&&read.length==sizeof(text)-1&&
		!memcmp(truncated,text,sizeof(truncated)),
		"clipboard read wrapper explicitly requests and reports a bounded truncation"
	);
	check(
		gui_window_client_clipboard_read_text(
			client,generation,complete,sizeof(text)-1,false,&read
		)==0&&read.copied==sizeof(text)-1&&!memcmp(complete,text,sizeof(text)-1),
		"clipboard read wrapper retrieves the complete immutable UTF-8 selection"
	);
	errno=0;
	check(
		gui_window_client_clipboard_read_text(
			client,generation-1,complete,sizeof(text)-1,false,&read
		)<0&&errno==EAGAIN&&read.generation==generation,
		"clipboard read wrapper exposes current metadata after a stale-generation request"
	);
}

static void test_manager(gui_window_client*client){
	struct window_ioctl_manager status={0};
	struct window_ioctl_manager_snapshot snapshot={0};
	struct window_ioctl_manager_capture capture={0};
	struct window_ioctl_window window={0};
	uint8_t pixels[4U*3U*2U]={0};
	uint8_t screen[32]={0};
	check(gui_window_client_set_title(client,"Desktop Shell")==0&&
		!strcmp(mock.title,"Desktop Shell"),"title wrapper submits a bounded application title");
	check(gui_window_client_manager_claim(client,&status)==0&&client->manager_claimed&&
		status.generation==12&&status.window_count==3&&status.focused_id==19,
		"manager claim returns the initial scene snapshot");
	check(gui_window_client_manager_status(client,&status)==0&&status.generation==13&&
		status.flags&WINDOW_MANAGER_CLAIMED,"manager status refreshes generation and focus state");
	check(gui_window_client_manager_window(client,0,1,0,status.generation,&window)==0&&
		window.index==1&&window.id==41&&!strcmp(window.title,"Editor"),
		"manager enumeration returns a versioned indexed window record");
	check(gui_window_client_manager_window(
		client,WINDOW_QUERY_BY_ID,0,52,0,&window
	)==0&&window.index==2&&window.id==52,"manager lookup by id returns the authoritative list index");
	check(gui_window_client_manager_snapshot(
		client,52,0,3,2,WINDOW_FORMAT_BGRA8888,pixels,sizeof(pixels),&snapshot
	)==0&&snapshot.stride==12&&snapshot.copied==sizeof(pixels)&&snapshot.frame==91&&
		pixels[0]==0x5a&&mock.last_manager_snapshot.id==52,
		"manager snapshot copies a bounded generation-stamped BGRA preview");
	check(gui_window_client_manager_capture(client,WINDOW_FORMAT_BGRA8888,NULL,0,&capture)==0&&
		capture.width==3&&capture.height==2&&capture.stride==16&&!capture.copied,
		"manager capture without a buffer reports the output size and stride");
	check(gui_window_client_manager_capture(
		client,WINDOW_FORMAT_BGRA8888,screen,sizeof(screen),&capture
	)==0&&capture.copied==sizeof(screen)&&screen[0]==0x6b&&screen[31]==0x6b,
		"manager capture copies every padded row of the output");
	check(gui_window_client_manager_capture(client,WINDOW_FORMAT_BGRA8888,screen,16,&capture)<0&&
		errno==ENOSPC,"manager capture refuses a buffer smaller than the output");
	check(gui_window_client_manager_activate(client,52,true,41)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_ACTIVATE&&
		mock.last_manager_action.value==WINDOW_MANAGER_ACTIVATE_DESKTOP&&
		mock.last_manager_action.cookie==41,"manager activation can switch the target desktop");
	check(gui_window_client_manager_move(client,52,-8,19,42)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_MOVE&&
		mock.last_manager_action.x==-8&&mock.last_manager_action.y==19,
		"manager move preserves signed output coordinates");
	check(gui_window_client_manager_resize(client,52,640,480,43)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_RESIZE&&
		mock.last_manager_action.width==640&&mock.last_manager_action.height==480,
		"manager resize forwards a nonempty client geometry");
	check(gui_window_client_manager_set_border(client,52,4,0xff539bd1U,44)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_SET_BORDER&&
		mock.last_manager_action.width==4&&mock.last_manager_action.value==0xff539bd1U&&
		mock.last_manager_action.cookie==44,
		"manager border forwards the complete width and ARGB color");
	check(gui_window_client_manager_set_desktop(
		client,52,WINDOW_UAPI_DESKTOP_ACTIVE,45
	)==0&&mock.last_manager_action.action==WINDOW_MANAGER_SET_DESKTOP&&
		mock.last_manager_action.value==WINDOW_UAPI_DESKTOP_ACTIVE,
		"manager desktop assignment accepts the active-desktop sentinel");
	check(gui_window_client_manager_restack(client,52,WINDOW_RESTACK_LOWER,46)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_LOWER,
		"manager restack maps public raise and lower operations");
	check(gui_window_client_manager_set_visible(client,52,false,47)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_SET_VISIBLE&&
		!mock.last_manager_action.value,"manager visibility forwards a boolean state");
	check(gui_window_client_manager_close_window(client,52)==0&&
		mock.last_manager_action.action==WINDOW_MANAGER_CLOSE,
		"manager close targets another window without closing the manager descriptor");
	check(gui_window_client_manager_release(client)==0&&!client->manager_claimed&&!mock.manager,
		"manager release clears client and kernel ownership state");
}

static void test_accessibility(gui_window_client*client){
	gui_accessibility_node nodes[2]={0};
	gui_accessibility_tree tree;
	struct window_ioctl_accessibility_owner owner={0};
	struct window_ioctl_accessibility_window window={0};
	struct window_ioctl_accessibility_read read={0};
	struct window_accessibility_node published[2]={0};
	char text[32]={0};
	uint64_t generation=0;
	check(gui_accessibility_tree_init(&tree,nodes,2)==0,"accessibility test creates a bounded semantic tree");
	nodes[0]=(gui_accessibility_node){
		.id=7,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame={4,5,80,32},
		.name="Launch",
		.name_length=sizeof("Launch")-1,
	};
	check(gui_accessibility_upsert(&tree,&nodes[0])==0&&tree.count==1,
		"accessibility test inserts an actionable button node");
	check(gui_window_client_accessibility_set(client,&tree,&generation)==0&&generation==2&&
		mock.accessibility_node_count==1&&!strcmp(mock.accessibility_text,"Launch"),
		"window client packs semantic nodes and publishes a generation-stamped snapshot");
	check(gui_window_client_accessibility_claim(client,&owner)==0&&client->accessibility_claimed&&
		owner.flags==WINDOW_ACCESSIBILITY_OWNER_CLAIMED,
		"window client claims the independent accessibility owner role");
	check(gui_window_client_accessibility_status(client,&owner)==0&&owner.window_count==1&&
		owner.generation==mock.accessibility_generation,
		"accessibility owner status returns the current scene generation");
	check(gui_window_client_accessibility_window(
		client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,17,owner.generation,&window
	)==0&&window.id==17&&window.snapshot_generation==generation&&window.node_count==1,
		"accessibility enumeration returns the target snapshot generation and node count");
	check(gui_window_client_accessibility_read(
		client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,17,generation,published,2,text,sizeof(text),&read
	)==0&&read.node_count==1&&published[0].id==7&&published[0].name_length==6&&
		!memcmp(text,"Launch",6),
		"accessibility read copies the immutable node array and packed text");
	check(gui_window_client_accessibility_action(
		client,17,generation,7,GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,55
	)==0&&mock.last_accessibility_action.node_id==7&&
		mock.last_accessibility_action.action==GUI_ACCESSIBILITY_ACTION_ACTIVATE&&
		mock.last_accessibility_action.cookie==55,
		"accessibility action forwards the node, action, generation, and cookie");
	check(gui_window_client_accessibility_set(client,&tree,&generation)==0&&generation==3,
		"republishing a semantic tree advances its snapshot generation");
	errno=0;
	check(gui_window_client_accessibility_read(
		client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,17,2,published,2,text,sizeof(text),&read
	)<0&&errno==EAGAIN&&read.generation==generation,
		"stale accessibility reads return the replacement generation for retry");
	check(gui_window_client_accessibility_release(client)==0&&!client->accessibility_claimed,
		"accessibility release clears the client owner state");
}

static void test_events(gui_window_client*client){
	struct window_event expected={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.serial=9,
		.cookie=44,
		.x=1,
		.y=2,
		.width=1024,
		.height=8,
	};
	struct window_event event;
	check(!gui_window_client_event_replaces_buffer(client,NULL),
		"window client rejects an absent configure event");
	client->caps.features&=~WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS;
	check(gui_window_client_event_replaces_buffer(client,&expected),
		"window client conservatively remaps for a legacy kernel");
	client->caps.features|=WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS;
	check(!gui_window_client_event_replaces_buffer(client,&expected),
		"window client preserves mappings for precise state-only configure events");
	expected.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED;
	check(gui_window_client_event_replaces_buffer(client,&expected),
		"window client recognizes configure events that replace staging");
	client->info_valid=true;
	mock_event(&expected,7,true,false);
	check(gui_window_client_next_event(client,&event)==1&&event.serial==9&&
		event.cookie==44&&!client->info_valid,
		"event reader retries EINTR and assembles short reads");
	check(gui_window_client_next_event(client,&event)==0&&errno==EAGAIN,
		"nonblocking event read reports an empty queue without failure");
	mock_event(&expected,5,false,true);
	check(gui_window_client_next_event(client,&event)==0&&client->event_partial_size==5&&
		gui_window_client_next_event(client,&event)==1&&client->event_partial_size==0,
		"event reader preserves a partial record across EAGAIN");
	mock.event_offset=sizeof(struct window_event);
	check(gui_window_client_wait_event(client,&event,0)==0,
		"event wait reports a nonblocking timeout");
}

static void test_destroy_close(gui_window_client*client){
	mock.sequence_length=0,mock.sequence[0]='\0';
	check(gui_window_client_destroy(client)==0&&!strcmp(mock.sequence,"UD")&&
		!client->created&&!client->mapping,"destroy unmaps before destroying the kernel surface");
	check(gui_window_client_close(client)==0&&mock.close_count==1&&!gui_window_client_is_open(client),
		"close releases the descriptor and resets client state");
}

static void test_external_destroy(void){
	gui_window_client client;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_DESTROYED,
	};
	unsigned unmaps;
	gui_window_client_init(&client);
	check(gui_window_client_set_ops(&client,&mock_ops,&mock)==0,
		"external destroy fixture accepts the mock transport");
	test_open_create(&client);
	unmaps=mock.unmap_count;
	mock_event(&event,0,false,false);
	check(gui_window_client_next_event(&client,&event)==1&&!client.created&&
		client.mapping==mock.pixels&&client.mapping_size==4096,
		"external destroy keeps the active mapping available for cleanup");
	check(gui_window_client_close(&client)==0&&mock.unmap_count==unmaps+1&&
		!client.mapping&&!gui_window_client_is_open(&client),
		"closing an externally destroyed window releases its mapping exactly once");
}

int main(void){
	gui_window_client client;
	memset(&mock,0,sizeof(mock));
	mock.clipboard_generation=1;
	mock.accessibility_generation=1;
	mock.accessibility_snapshot_generation=1;
	gui_window_client_init(&client);
	check(gui_window_client_set_ops(&client,&mock_ops,&mock)==0,
		"window client accepts a complete transport implementation");
	test_open_create(&client);
	test_resize(&client);
	test_external_resize_after_map(&client);
	test_controls(&client);
	test_clipboard(&client);
	test_manager(&client);
	test_accessibility(&client);
	test_events(&client);
	test_destroy_close(&client);
	test_external_destroy();
	if(failures){
		printf("Window client selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("Window client selftest: all checks passed\n");
	return 0;
}
