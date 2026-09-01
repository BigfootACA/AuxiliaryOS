/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system.h"
#include"input-options.h"
#include"output-list.h"
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<limits.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

typedef struct desktop_shell_options desktop_shell_options;
typedef struct desktop_shell_poll_entry desktop_shell_poll_entry;

typedef struct desktop_shell_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}desktop_shell_dirent64;

#define DESKTOP_SHELL_DIRECTORY_BUFFER 4096U
#define DESKTOP_SHELL_INPUT_INITIAL_CAPACITY 8U

enum desktop_shell_poll_kind{
	DESKTOP_SHELL_POLL_DISPLAY,
	DESKTOP_SHELL_POLL_INPUT,
};

struct desktop_shell_options{
	gui_desktop_shell_mode mode;
	gui_desktop_shell_theme theme;
	desktop_shell_output_list displays;
	desktop_shell_input_specs inputs;
	gui_desktop_shell_app*apps;
	size_t app_count;
	size_t app_capacity;
	bool discover_inputs;
	bool once;
};

struct desktop_shell_poll_entry{
	unsigned kind;
	size_t index;
};

static volatile int desktop_shell_stopping;
static desktop_shell_options desktop_shell_main_options;
static desktop_shell_display*desktop_shell_main_displays;
static desktop_shell_input_device*desktop_shell_main_inputs;

static void desktop_shell_signal(int signal_number){
	(void)signal_number;
	desktop_shell_stopping=1;
}

static void desktop_shell_usage(void){
	puts("Usage: desktop-shell [OPTIONS]\n"
	     "\n"
	     "Run one adaptive desktop shell surface on each selected display.\n"
	     "\n"
	     "  -d, --display INDEX       use a display index (repeatable)\n"
	     "  -i, --input DEVICE        use an evdev device (repeatable)\n"
	     "      --input-display DISPLAY:DEVICE\n"
	     "                             bind an evdev device to one display\n"
	     "  -m, --mode MODE           auto, desktop, or mobile\n"
	     "  -t, --theme THEME         dark, light, or high-contrast\n"
	     "  -a, --app NAME=COMMAND    add an application launcher (repeatable)\n"
	     "      --input-discovery     probe legacy evdev fallback devices\n"
	     "      --no-input-discovery  do not probe /dev/input/eventN\n"
	     "      --once                render once and exit\n"
	     "  -h, --help                display this help and exit");
}

static int desktop_shell_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int desktop_shell_parse_mode(const char*text,gui_desktop_shell_mode*mode){
	if(!strcmp(text,"auto"))*mode=GUI_DESKTOP_SHELL_MODE_AUTO;
	else if(!strcmp(text,"desktop"))*mode=GUI_DESKTOP_SHELL_MODE_DESKTOP;
	else if(!strcmp(text,"mobile"))*mode=GUI_DESKTOP_SHELL_MODE_MOBILE;
	else return -1;
	return 0;
}

static int desktop_shell_parse_theme(const char*text,gui_desktop_shell_theme*theme){
	if(!strcmp(text,"dark"))*theme=GUI_DESKTOP_SHELL_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=GUI_DESKTOP_SHELL_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=GUI_DESKTOP_SHELL_THEME_HIGH_CONTRAST;
	else return -1;
	return 0;
}

static int desktop_shell_reserve_apps(desktop_shell_options*options,size_t required){
	gui_desktop_shell_app*apps;
	size_t capacity;
	if(required<=options->app_capacity)return 0;
	capacity=options->app_capacity?:GUI_DESKTOP_SHELL_INITIAL_APPS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*apps)){errno=EOVERFLOW;return -1;}
	if(!(apps=realloc(options->apps,capacity*sizeof(*apps))))return -1;
	options->apps=apps,options->app_capacity=capacity;
	return 0;
}

static void desktop_shell_options_destroy(desktop_shell_options*options){
	if(!options)return;
	desktop_shell_output_list_destroy(&options->displays);
	desktop_shell_input_specs_clear(&options->inputs);
	if(options->apps)for(size_t index=0;index<options->app_count;index++){
		free(options->apps[index].name);
		free(options->apps[index].command);
	}
	free(options->apps);
	*options=(desktop_shell_options){0};
}

static int desktop_shell_parse_app(desktop_shell_options*options,const char*text){
	const char*separator;
	char*name,*command;
	size_t name_length;
	gui_desktop_shell_app*app;
	if(!options||!text){errno=EINVAL;return -1;}
	separator=strchr(text,'=');
	if(!separator||separator==text||!separator[1]){errno=EINVAL;return -1;}
	name_length=(size_t)(separator-text);
	if(options->app_count>UINT32_MAX-100U){errno=EOVERFLOW;return -1;}
	if(!(name=strndup(text,name_length)))return -1;
	if(!(command=strdup(separator+1))){
		int saved=errno;
		free(name),errno=saved;
		return -1;
	}
	if(desktop_shell_reserve_apps(options,options->app_count+1U)<0){
		int saved=errno;
		free(name),free(command),errno=saved;
		return -1;
	}
	app=&options->apps[options->app_count];
	*app=(gui_desktop_shell_app){
		.id=100U+(uint32_t)options->app_count,
		.name=name,
		.command=command,
	};
	options->app_count++;
	return 0;
}

static int desktop_shell_parse_input_display(
	desktop_shell_options*options,const char*text
){
	const char*separator;
	char output_text[16];
	size_t length;
	unsigned output;
	if(!options||!text)return -1;
	separator=strchr(text,':');
	if(!separator||separator==text||!separator[1])return -1;
	length=(size_t)(separator-text);
	if(length>=sizeof(output_text))return -1;
	memcpy(output_text,text,length),output_text[length]=0;
	if(desktop_shell_parse_unsigned(
		output_text,WINDOW_OUTPUT_INDEX_MAX,&output
	)<0)return -1;
	return desktop_shell_input_specs_add(&options->inputs,separator+1,output,true);
}

static int desktop_shell_parse_options(
	int argc,char**argv,desktop_shell_options*options
){
	enum{
		DESKTOP_SHELL_OPT_NO_DISCOVERY=256,
		DESKTOP_SHELL_OPT_DISCOVERY,
		DESKTOP_SHELL_OPT_ONCE,
		DESKTOP_SHELL_OPT_INPUT_DISPLAY,
	};
	static const struct option long_options[]={
		{"display",required_argument,NULL,'d'},
		{"input",required_argument,NULL,'i'},
		{"input-display",required_argument,NULL,DESKTOP_SHELL_OPT_INPUT_DISPLAY},
		{"mode",required_argument,NULL,'m'},
		{"theme",required_argument,NULL,'t'},
		{"app",required_argument,NULL,'a'},
		{"input-discovery",no_argument,NULL,DESKTOP_SHELL_OPT_DISCOVERY},
		{"no-input-discovery",no_argument,NULL,DESKTOP_SHELL_OPT_NO_DISCOVERY},
		{"once",no_argument,NULL,DESKTOP_SHELL_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	*options=(desktop_shell_options){
		.mode=GUI_DESKTOP_SHELL_MODE_AUTO,
		.theme=GUI_DESKTOP_SHELL_THEME_DARK,
		.discover_inputs=false,
	};
	while((option=getopt_long(argc,argv,"d:i:m:t:a:h",long_options,NULL))!=-1)switch(option){
	case 'd':{
		unsigned output;
		if(desktop_shell_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&output)<0||
			desktop_shell_output_list_add(&options->displays,output)<0)return -1;
		break;
	}
	case 'i':
		if(desktop_shell_input_specs_add(&options->inputs,optarg,0,false)<0)return -1;
		break;
	case DESKTOP_SHELL_OPT_INPUT_DISPLAY:
		if(desktop_shell_parse_input_display(options,optarg)<0)return -1;
		break;
	case 'm':if(desktop_shell_parse_mode(optarg,&options->mode)<0)return -1;break;
	case 't':if(desktop_shell_parse_theme(optarg,&options->theme)<0)return -1;break;
	case 'a':if(desktop_shell_parse_app(options,optarg)<0)return -1;break;
	case DESKTOP_SHELL_OPT_DISCOVERY:options->discover_inputs=true;break;
	case DESKTOP_SHELL_OPT_NO_DISCOVERY:options->discover_inputs=false;break;
	case DESKTOP_SHELL_OPT_ONCE:options->once=true;break;
	case 'h':desktop_shell_usage();return 1;
	default:return -1;
	}
	if(optind!=argc)return -1;
	return 0;
}

static void desktop_shell_close_displays(
	desktop_shell_display*displays,size_t count
){
	for(size_t index=0;index<count;index++)desktop_shell_display_close(&displays[index]);
}

static int desktop_shell_discover_outputs(desktop_shell_output_list*outputs){
	uint8_t buffer[DESKTOP_SHELL_DIRECTORY_BUFFER];
	ssize_t length;
	int fd;
	int saved=0;
	if(unlikely(!outputs)){errno=EINVAL;return -1;}
	if((fd=open("/dev",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	for(;;){
		do length=getdents64(fd,buffer,sizeof(buffer));while(length<0&&errno==EINTR);
		if(length<=0)break;
		for(size_t offset=0;offset<(size_t)length;){
			desktop_shell_dirent64*entry=(void*)(buffer+offset);
			size_t minimum=offsetof(desktop_shell_dirent64,name)+1U;
			size_t remaining=(size_t)length-offset,name_space;
			unsigned output;
			if(remaining<minimum||entry->record_length<minimum||entry->record_length>remaining){
				saved=EIO;
				goto out;
			}
			name_space=entry->record_length-
				offsetof(desktop_shell_dirent64,name);
			if(!memchr(entry->name,'\0',name_space)){
				saved=EIO;
				goto out;
			}
			offset+=entry->record_length;
			if(!desktop_shell_output_parse_name(entry->name,&output))continue;
			if(desktop_shell_output_list_add(outputs,output)<0&&errno!=EEXIST){
				saved=errno;
				goto out;
			}
		}
	}
	if(length<0)saved=errno;
out:
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){
		desktop_shell_output_list_destroy(outputs);
		errno=saved;
		return -1;
	}
	desktop_shell_output_list_sort(outputs);
	return 0;
}

static int desktop_shell_open_displays(
	const desktop_shell_options*options,desktop_shell_display**result,
	size_t*display_count
){
	desktop_shell_output_list discovered={0};
	const desktop_shell_output_list*candidates;
	desktop_shell_display*displays;
	size_t count=0;
	int saved;
	if(result)*result=NULL;
	if(unlikely(!options||!result||!display_count)){errno=EINVAL;return -1;}
	candidates=&options->displays;
	if(!candidates->count){
		if(desktop_shell_discover_outputs(&discovered)<0)return -1;
		candidates=&discovered;
	}
	if(!candidates->count){
		desktop_shell_output_list_destroy(&discovered);
		errno=ENODEV;
		return -1;
	}
	if(candidates->count>SIZE_MAX/sizeof(*displays)){
		desktop_shell_output_list_destroy(&discovered);
		errno=EOVERFLOW;
		return -1;
	}
	if(!(displays=calloc(candidates->count,sizeof(*displays)))){
		desktop_shell_output_list_destroy(&discovered);
		return -1;
	}
	for(size_t index=0;index<candidates->count;index++){
		unsigned output=candidates->items[index];
		if(desktop_shell_display_open(
			&displays[count],output,options->mode,options->theme
		)<0){
			if(options->displays.count||
				(errno!=ENOENT&&errno!=ENODEV&&errno!=ENXIO))
				fprintf(
					stderr,"desktop-shell: /dev/window%u: %s\n",
					output,strerror(errno)
				);
			continue;
		}
		for(size_t app=0;app<options->app_count;app++)
			if(gui_desktop_shell_add_app(
				&displays[count].shell,options->apps[app].id,
				options->apps[app].name,options->apps[app].command
			)<0){
				int saved=errno;
				fprintf(stderr,"desktop-shell: app %s: %s\n",options->apps[app].name,strerror(errno));
				desktop_shell_display_close(&displays[count]);
				errno=saved;
				goto fail;
			}
		count++;
	}
	desktop_shell_output_list_destroy(&discovered);
	if(!count){free(displays);errno=ENODEV;return -1;}
	*result=displays;
	*display_count=count;
	return 0;
fail:
	saved=errno;
	desktop_shell_close_displays(displays,count);
	desktop_shell_output_list_destroy(&discovered);
	free(displays);
	errno=saved;
	return -1;
}

static void desktop_shell_close_inputs(
	desktop_shell_input_device*inputs,size_t count
){
	for(size_t index=0;index<count;index++)desktop_shell_input_close(&inputs[index]);
}

static int desktop_shell_input_array_reserve(
	desktop_shell_input_device**inputs,size_t*capacity,size_t required
){
	desktop_shell_input_device*next;
	size_t next_capacity;
	if(required<=*capacity)return 0;
	next_capacity=*capacity?:DESKTOP_SHELL_INPUT_INITIAL_CAPACITY;
	while(next_capacity<required){
		if(next_capacity>SIZE_MAX/2U){next_capacity=required;break;}
		next_capacity*=2U;
	}
	if(next_capacity>SIZE_MAX/sizeof(*next)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*inputs,next_capacity*sizeof(*next))))return -1;
	*inputs=next,*capacity=next_capacity;
	return 0;
}

static bool desktop_shell_input_event_name(const char*name){
	if(!name||strncmp(name,"event",5)||!name[5])return false;
	for(name+=5;*name;name++)if(*name<'0'||*name>'9')return false;
	return true;
}

static size_t desktop_shell_input_target(
	const desktop_shell_input_spec*spec,desktop_shell_display*displays,
	size_t display_count
){
	for(size_t index=0;index<display_count;index++)if(displays[index].active&&
		(!spec||!spec->output_bound||displays[index].output==spec->output))return index;
	return SIZE_MAX;
}

static int desktop_shell_open_input_candidate(
	desktop_shell_input_device**inputs,size_t*count,size_t*capacity,
	const char*path,size_t display_index,desktop_shell_display*display
){
	if(*count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(desktop_shell_input_array_reserve(inputs,capacity,*count+1U)<0)return -1;
	if(desktop_shell_input_open(
		&(*inputs)[*count],path,display->shell.width,display->shell.height
	)<0)return 1;
	(*inputs)[*count].display_index=display_index;
	(*count)++;
	return 0;
}

static int desktop_shell_discover_inputs(
	desktop_shell_input_device**inputs,size_t*count,size_t*capacity,
	desktop_shell_display*displays,size_t display_count
){
	uint8_t buffer[DESKTOP_SHELL_DIRECTORY_BUFFER];
	size_t target=desktop_shell_input_target(NULL,displays,display_count);
	ssize_t length;
	int fd,saved=0;
	if(target==SIZE_MAX)return 0;
	if((fd=open("/dev/input",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0){
		if(errno==ENOENT||errno==ENODEV)return 0;
		return -1;
	}
	for(;;){
		do length=getdents64(fd,buffer,sizeof(buffer));while(length<0&&errno==EINTR);
		if(length<=0)break;
		for(size_t offset=0;offset<(size_t)length;){
			desktop_shell_dirent64*entry=(void*)(buffer+offset);
			size_t minimum=offsetof(desktop_shell_dirent64,name)+1U;
			size_t remaining=(size_t)length-offset,name_space;
			char path[DESKTOP_SHELL_DIRECTORY_BUFFER];
			int opened,written;
			if(remaining<minimum||entry->record_length<minimum||entry->record_length>remaining){
				saved=EIO;
				goto out;
			}
			name_space=entry->record_length-offsetof(desktop_shell_dirent64,name);
			if(!memchr(entry->name,'\0',name_space)){
				saved=EIO;
				goto out;
			}
			offset+=entry->record_length;
			if(!desktop_shell_input_event_name(entry->name))continue;
			written=snprintf(path,sizeof(path),"/dev/input/%s",entry->name);
			if(written<0||(size_t)written>=sizeof(path))continue;
			opened=desktop_shell_open_input_candidate(
				inputs,count,capacity,path,target,&displays[target]
			);
			if(opened<0){saved=errno;goto out;}
			if(opened>0&&errno!=ENOENT)
				fprintf(stderr,"desktop-shell: %s: %s\n",path,strerror(errno));
		}
	}
	if(length<0)saved=errno;
out:
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){errno=saved;return -1;}
	return 0;
}

static int desktop_shell_open_inputs(
	const desktop_shell_options*options,desktop_shell_input_device**result,
	size_t*input_count,desktop_shell_display*displays,size_t display_count
){
	desktop_shell_input_device*inputs=NULL;
	size_t capacity=0,count=0;
	int saved;
	if(result)*result=NULL;
	if(!options||!result||!input_count||!displays){errno=EINVAL;return -1;}
	for(size_t index=0;index<options->inputs.count;index++){
		const desktop_shell_input_spec*spec=&options->inputs.items[index];
		size_t target=desktop_shell_input_target(spec,displays,display_count);
		int opened;
		if(target==SIZE_MAX){
			if(spec->output_bound){errno=ENODEV;goto fail;}
			continue;
		}
		opened=desktop_shell_open_input_candidate(
			&inputs,&count,&capacity,spec->path,target,&displays[target]
		);
		if(opened<0)goto fail;
		if(opened>0)fprintf(stderr,"desktop-shell: %s: %s\n",spec->path,strerror(errno));
	}
	if(!options->inputs.count&&options->discover_inputs&&desktop_shell_discover_inputs(
		&inputs,&count,&capacity,displays,display_count
	)<0)goto fail;
	*result=inputs;
	*input_count=count;
	return 0;
fail:
	saved=errno;
	desktop_shell_close_inputs(inputs,count);
	free(inputs);
	errno=saved;
	return -1;
}

static desktop_shell_display*desktop_shell_primary_display(
	desktop_shell_display*displays,size_t count
){
	for(size_t index=0;index<count;index++)if(displays[index].active)return &displays[index];
	return NULL;
}

static size_t desktop_shell_poll_build(
	desktop_shell_display*displays,size_t display_count,
	desktop_shell_input_device*inputs,size_t input_count,
	struct pollfd*pollfds,desktop_shell_poll_entry*entries
){
	size_t count=0;
	for(size_t index=0;index<display_count;index++)if(displays[index].active){
		pollfds[count]=(struct pollfd){.fd=displays[index].client.fd,.events=POLLIN};
		entries[count++]=(desktop_shell_poll_entry){DESKTOP_SHELL_POLL_DISPLAY,index};
	}
	for(size_t index=0;index<input_count;index++)if(inputs[index].active){
		pollfds[count]=(struct pollfd){.fd=inputs[index].fd,.events=POLLIN};
		entries[count++]=(desktop_shell_poll_entry){DESKTOP_SHELL_POLL_INPUT,index};
	}
	return count;
}

static bool desktop_shell_update_displays(
	desktop_shell_display*displays,size_t display_count
){
	bool running=false;
	for(size_t index=0;index<display_count;index++)if(displays[index].active){
		if(!displays[index].shell.running)return false;
		if(gui_desktop_shell_tick(&displays[index].shell)<0)
			fprintf(stderr,"desktop-shell: clock: %s\n",strerror(errno));
		if(desktop_shell_display_flush(&displays[index])<0)
			fprintf(stderr,"desktop-shell: display %u: %s\n",displays[index].output,strerror(errno));
		running=true;
	}
	return running;
}

static void desktop_shell_poll_dispatch(
	desktop_shell_display*displays,size_t display_count,
	desktop_shell_input_device*inputs,size_t input_count,
	struct pollfd*pollfds,const desktop_shell_poll_entry*entries,size_t poll_count
){
	for(size_t item=0;item<poll_count;item++){
		short events=pollfds[item].revents;
		if(!events)continue;
		if(entries[item].kind==DESKTOP_SHELL_POLL_DISPLAY){
			desktop_shell_display*display=&displays[entries[item].index];
			if((events&(POLLERR|POLLHUP|POLLNVAL))||
				(events&POLLIN&&desktop_shell_display_events(display)<0)){
				fprintf(stderr,"desktop-shell: display %u disconnected\n",display->output);
				desktop_shell_display_close(display);
			}
		}else if(entries[item].kind==DESKTOP_SHELL_POLL_INPUT){
			desktop_shell_input_device*input=&inputs[entries[item].index];
			desktop_shell_display*display=NULL;
			if(input->display_index<display_count&&displays[input->display_index].active)
				display=&displays[input->display_index];
			else{
				display=desktop_shell_primary_display(displays,display_count);
				if(display){
					for(size_t display_index=0;display_index<display_count;display_index++)
						if(&displays[display_index]==display){
							input->display_index=display_index;
							break;
						}
				}
			}
			if(!display)continue;
			if((events&(POLLERR|POLLHUP|POLLNVAL))||
				(events&POLLIN&&desktop_shell_input_events(input,&display->shell)<0)){
				fprintf(stderr,"desktop-shell: input disconnected: %s\n",strerror(errno));
				desktop_shell_input_close(input);
			}
		}
	}
	(void)input_count;
}

static int desktop_shell_run(
	desktop_shell_display*displays,size_t display_count,
	desktop_shell_input_device*inputs,size_t input_count
){
	desktop_shell_poll_entry*entries;
	struct pollfd*pollfds;
	size_t capacity;
	int result=0,saved;
	if(display_count>SIZE_MAX-input_count){errno=EOVERFLOW;return -1;}
	capacity=display_count+input_count;
	if(capacity>SIZE_MAX/sizeof(*pollfds)||capacity>SIZE_MAX/sizeof(*entries)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(pollfds=calloc(capacity,sizeof(*pollfds))))return -1;
	if(!(entries=calloc(capacity,sizeof(*entries)))){
		free(pollfds);
		return -1;
	}
	while(!desktop_shell_stopping&&desktop_shell_update_displays(displays,display_count)){
		size_t poll_count=desktop_shell_poll_build(
			displays,display_count,inputs,input_count,pollfds,entries
		);
		int polled=poll(pollfds,poll_count,1000);
		if(polled<0&&errno==EINTR)continue;
		if(polled<0){result=-1;break;}
		if(polled>0)desktop_shell_poll_dispatch(
			displays,display_count,inputs,input_count,pollfds,entries,poll_count
		);
		desktop_shell_reap(displays,display_count);
	}
	if(!result&&!desktop_shell_primary_display(displays,display_count)){
		errno=ENODEV;
		result=-1;
	}
	saved=errno;
	free(entries);
	free(pollfds);
	errno=saved;
	return result;
}

int main(int argc,char**argv){
	size_t display_count=0,input_count=0;
	int result,saved;
	result=desktop_shell_parse_options(argc,argv,&desktop_shell_main_options);
	if(result>0){desktop_shell_options_destroy(&desktop_shell_main_options);return 0;}
	if(result<0){
		desktop_shell_usage();
		desktop_shell_options_destroy(&desktop_shell_main_options);
		return 2;
	}
	if(signal(SIGINT,desktop_shell_signal)==SIG_ERR||
		signal(SIGTERM,desktop_shell_signal)==SIG_ERR){
		saved=errno;
		fprintf(stderr,"desktop-shell: signal: %s\n",strerror(errno));
		desktop_shell_options_destroy(&desktop_shell_main_options);
		errno=saved;
		return 1;
	}
	if(desktop_shell_open_displays(
		&desktop_shell_main_options,&desktop_shell_main_displays,&display_count
	)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: no usable display: %s\n",strerror(errno));
		desktop_shell_options_destroy(&desktop_shell_main_options);
		errno=saved;
		return 1;
	}
	if(desktop_shell_open_inputs(
		&desktop_shell_main_options,&desktop_shell_main_inputs,&input_count,
		desktop_shell_main_displays,display_count
	)<0){
		saved=errno;
		desktop_shell_close_displays(desktop_shell_main_displays,display_count);
		free(desktop_shell_main_displays);
		desktop_shell_main_displays=NULL;
		desktop_shell_options_destroy(&desktop_shell_main_options);
		errno=saved;
		return 1;
	}
	if(desktop_shell_main_options.once)
		result=desktop_shell_update_displays(desktop_shell_main_displays,display_count)?0:1;
	else result=desktop_shell_run(
		desktop_shell_main_displays,display_count,
		desktop_shell_main_inputs,input_count
	);
	saved=errno;
	desktop_shell_close_inputs(desktop_shell_main_inputs,input_count);
	free(desktop_shell_main_inputs);
	desktop_shell_main_inputs=NULL;
	desktop_shell_close_displays(desktop_shell_main_displays,display_count);
	free(desktop_shell_main_displays);
	desktop_shell_main_displays=NULL;
	if(result<0)fprintf(stderr,"desktop-shell: %s\n",strerror(saved));
	desktop_shell_options_destroy(&desktop_shell_main_options);
	errno=saved;
	return result<0?1:result;
}
