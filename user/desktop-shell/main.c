/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system.h"
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct desktop_shell_options desktop_shell_options;
typedef struct desktop_shell_input_option desktop_shell_input_option;
typedef struct desktop_shell_poll_entry desktop_shell_poll_entry;

enum desktop_shell_poll_kind{
	DESKTOP_SHELL_POLL_DISPLAY,
	DESKTOP_SHELL_POLL_INPUT,
};

struct desktop_shell_input_option{
	const char*path;
	unsigned output;
	bool output_selected;
};

struct desktop_shell_options{
	gui_desktop_shell_mode mode;
	gui_desktop_shell_theme theme;
	unsigned displays[DESKTOP_SHELL_MAX_DISPLAYS];
	desktop_shell_input_option inputs[DESKTOP_SHELL_MAX_INPUTS];
	gui_desktop_shell_app*apps;
	size_t display_count;
	size_t input_count;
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
static desktop_shell_display desktop_shell_main_displays[DESKTOP_SHELL_MAX_DISPLAYS];
static desktop_shell_input_device desktop_shell_main_inputs[DESKTOP_SHELL_MAX_INPUTS];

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
	free(options->apps);
	*options=(desktop_shell_options){0};
}

static int desktop_shell_parse_app(desktop_shell_options*options,const char*text){
	const char*separator;
	size_t name_length,command_length;
	gui_desktop_shell_app*app;
	if(!options||!text){errno=EINVAL;return -1;}
	separator=strchr(text,'=');
	if(!separator||separator==text||!separator[1])return -1;
	name_length=(size_t)(separator-text),command_length=strlen(separator+1);
	if(name_length>=GUI_DESKTOP_SHELL_NAME_MAX||
		command_length>=GUI_DESKTOP_SHELL_COMMAND_MAX)return -1;
	if(options->app_count>UINT32_MAX-100U){errno=EOVERFLOW;return -1;}
	if(desktop_shell_reserve_apps(options,options->app_count+1U)<0)return -1;
	app=&options->apps[options->app_count];
	memset(app,0,sizeof(*app));
	app->id=100U+(uint32_t)options->app_count;
	memcpy(app->name,text,name_length),app->name[name_length]=0;
	memcpy(app->command,separator+1,command_length+1);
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
	if(!text||options->input_count>=DESKTOP_SHELL_MAX_INPUTS)return -1;
	separator=strchr(text,':');
	if(!separator||separator==text||!separator[1])return -1;
	length=(size_t)(separator-text);
	if(length>=sizeof(output_text))return -1;
	memcpy(output_text,text,length),output_text[length]=0;
	if(desktop_shell_parse_unsigned(
		output_text,WINDOW_DEVICE_MAX-1,&output
	)<0)return -1;
	options->inputs[options->input_count++]=(desktop_shell_input_option){
		.path=separator+1,
		.output=output,
		.output_selected=true,
	};
	return 0;
}

static bool desktop_shell_has_display(
	const desktop_shell_options*options,unsigned output
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index]==output)return true;
	return false;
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
		if(desktop_shell_parse_unsigned(optarg,WINDOW_DEVICE_MAX-1,&output)<0||
			desktop_shell_has_display(options,output)||
			options->display_count>=DESKTOP_SHELL_MAX_DISPLAYS)return -1;
		options->displays[options->display_count++]=output;
		break;
	}
	case 'i':
		if(options->input_count>=DESKTOP_SHELL_MAX_INPUTS)return -1;
		options->inputs[options->input_count++]=(desktop_shell_input_option){.path=optarg};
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

static int desktop_shell_open_displays(
	const desktop_shell_options*options,desktop_shell_display*displays,
	size_t*display_count
){
	unsigned candidates[WINDOW_DEVICE_MAX];
	size_t count=0,candidate_count=options->display_count;
	if(candidate_count)memcpy(candidates,options->displays,candidate_count*sizeof(candidates[0]));
	else for(unsigned output=0;output<WINDOW_DEVICE_MAX;output++)candidates[candidate_count++]=output;
	for(size_t index=0;index<candidate_count&&count<DESKTOP_SHELL_MAX_DISPLAYS;index++){
		if(desktop_shell_display_open(
			&displays[count],candidates[index],options->mode,options->theme
		)<0){
			if(options->display_count||
				(errno!=ENOENT&&errno!=ENODEV&&errno!=ENXIO))
				fprintf(
					stderr,"desktop-shell: /dev/window%u: %s\n",
					candidates[index],strerror(errno)
				);
			continue;
		}
		for(size_t app=0;app<options->app_count;app++)
			if(gui_desktop_shell_add_app(
				&displays[count].shell,options->apps[app].id,
				options->apps[app].name,options->apps[app].command
			)<0){
				fprintf(stderr,"desktop-shell: app %s: %s\n",options->apps[app].name,strerror(errno));
				desktop_shell_display_close(&displays[count]);
				goto fail;
			}
		count++;
	}
	if(!count){errno=ENODEV;return -1;}
	*display_count=count;
	return 0;
fail:
	desktop_shell_close_displays(displays,count);
	return -1;
}

static void desktop_shell_close_inputs(
	desktop_shell_input_device*inputs,size_t count
){
	for(size_t index=0;index<count;index++)desktop_shell_input_close(&inputs[index]);
}

static int desktop_shell_open_inputs(
	const desktop_shell_options*options,desktop_shell_input_device*inputs,
	size_t*input_count,desktop_shell_display*displays,size_t display_count
){
	char paths[DESKTOP_SHELL_MAX_INPUTS][32];
	size_t candidate_count=options->input_count,count=0;
	if(!candidate_count&&options->discover_inputs)
		for(unsigned index=0;index<DESKTOP_SHELL_MAX_INPUTS;index++){
			(void)snprintf(paths[index],sizeof(paths[index]),"/dev/input/event%u",index);
			candidate_count++;
		}
	for(size_t index=0;index<candidate_count;index++){
		const char*path=options->input_count?options->inputs[index].path:paths[index];
		unsigned requested=options->input_count?options->inputs[index].output:0;
		size_t target=SIZE_MAX;
		if(options->input_count&&options->inputs[index].output_selected){
			for(size_t display=0;display<display_count;display++)if(
				displays[display].active&&displays[display].output==requested
			){
				target=display;
				break;
			}
		}else{
			for(size_t display=0;display<display_count;display++)if(displays[display].active){
				target=display;
				break;
			}
		}
		if(target==SIZE_MAX){
			if(options->input_count&&options->inputs[index].output_selected){
				desktop_shell_close_inputs(inputs,count);
				errno=ENODEV;
				return -1;
			}
			continue;
		}
		if(desktop_shell_input_open(
			&inputs[count],path,displays[target].shell.width,displays[target].shell.height
		)<0){
			if(options->input_count||errno!=ENOENT)
				fprintf(stderr,"desktop-shell: %s: %s\n",path,strerror(errno));
			continue;
		}
		inputs[count].display_index=target;
		count++;
	}
	*input_count=count;
	return 0;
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
	struct pollfd pollfds[DESKTOP_SHELL_MAX_DISPLAYS+DESKTOP_SHELL_MAX_INPUTS];
	desktop_shell_poll_entry entries[DESKTOP_SHELL_MAX_DISPLAYS+DESKTOP_SHELL_MAX_INPUTS];
	while(!desktop_shell_stopping&&desktop_shell_update_displays(displays,display_count)){
		size_t poll_count=desktop_shell_poll_build(
			displays,display_count,inputs,input_count,pollfds,entries
		);
		int result=poll(pollfds,poll_count,1000);
		if(result<0&&errno==EINTR)continue;
		if(result<0)return -1;
		if(result>0)desktop_shell_poll_dispatch(
			displays,display_count,inputs,input_count,pollfds,entries,poll_count
		);
		desktop_shell_reap(displays,display_count);
	}
	if(desktop_shell_primary_display(displays,display_count))return 0;
	errno=ENODEV;
	return -1;
}

int main(int argc,char**argv){
	size_t display_count=0,input_count=0;
	int result,saved;
	memset(desktop_shell_main_displays,0,sizeof(desktop_shell_main_displays));
	memset(desktop_shell_main_inputs,0,sizeof(desktop_shell_main_inputs));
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
		&desktop_shell_main_options,desktop_shell_main_displays,&display_count
	)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: no usable display: %s\n",strerror(errno));
		desktop_shell_options_destroy(&desktop_shell_main_options);
		errno=saved;
		return 1;
	}
	if(desktop_shell_open_inputs(
		&desktop_shell_main_options,desktop_shell_main_inputs,&input_count,
		desktop_shell_main_displays,display_count
	)<0){
		saved=errno;
		desktop_shell_close_displays(desktop_shell_main_displays,display_count);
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
	desktop_shell_close_displays(desktop_shell_main_displays,display_count);
	if(result<0)fprintf(stderr,"desktop-shell: %s\n",strerror(saved));
	desktop_shell_options_destroy(&desktop_shell_main_options);
	errno=saved;
	return result<0?1:result;
}
