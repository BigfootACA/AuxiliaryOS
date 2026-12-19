/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-ui.h"
#include<gui/bus.h>
#include<gui/i18n.h>
#include<gui/shell-prefs.h>
#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

/* Lives in tmpfs, so the menu greets each boot once, not each session restart. */
#define BOOTMENU_SHOWN_MARKER "/tmp/.bootmenu-shown"
/* The app's window at SHELL_PREFS_DPI_DEFAULT, and the room it leaves around it at least. */
#define BOOTMENU_APP_WIDTH 640U
#define BOOTMENU_APP_HEIGHT 480U
#define BOOTMENU_APP_MARGIN 48U

static void bootmenu_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Choose what to boot from the entries bootmgrd finds on the disks, in a window.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"  -s, --startup        the boot-time menu: the whole screen, offering AuxiliaryOS\n"
		"                       too, counting down, and only once per boot\n"
		"  -t, --timeout=SEC    seconds before the default entry boots with --startup\n"
		"                       (default: %d, negative waits)\n"
		"  -D, --default=ID     entry selected at first (default: %s)\n"
		"                       EFI IDs use loader:device, such as windows:sda7\n"
		"      --order=LIST     comma-separated entry IDs in display order\n"
		"      --hidden=LIST    comma-separated entry IDs to leave out\n"
		"      --next=ID        select ID for the next boot and consume it\n"
		"  -l, --list           print the entries bootmgrd offers and exit\n"
		"  -h, --help           display this help and exit\n",
		name,BOOTMENU_DEFAULT_TIMEOUT,BOOTMENU_ID_AUXILIARYOS
	);
}

static int bootmenu_parse_int(const char*text,int minimum,int maximum,int*result){
	char*end;
	long value;
	if(!text||!text[0])return -1;
	errno=0;
	value=strtol(text,&end,10);
	if(errno||*end||value<minimum||value>maximum)return -1;
	*result=(int)value;
	return 0;
}

static int bootmenu_parse_display(const char*text,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||*end||value>WINDOW_OUTPUT_INDEX_MAX)return -1;
	*result=(unsigned)value;
	return 0;
}

/* What bootmgrd offers, as the menu would show it. */
static int bootmenu_print(void){
	ipcbus_result result={0};
	bootmenu_list list={0};
	int bus,r=-1;
	if((bus=ipcbus_create())>=0&&ipcbus_read_property(bus,BOOTMGR_BUS_PATH,BOOTMGR_ENTRIES,&result)==0){
		r=bootmenu_wire_read(result.value,NULL,&list);
		ipcbus_result_release(bus,&result);
	}
	if(r<0){
		fprintf(stderr,"bootmenu: %s: %s\n",BOOTMGR_BUS_PATH,strerror(errno));
		if(bus>=0)(void)ipcbus_destroy(bus);
		return 1;
	}
	for(size_t index=0;index<list.count;index++){
		const bootmenu_entry*entry=&list.entries[index];
		printf("%s\t%s\t%s\t%s\n",entry->backend,entry->id,entry->title,entry->detail);
	}
	bootmenu_list_clear(&list);
	(void)ipcbus_destroy(bus);
	return 0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int bootmenu_app_e2e(void){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int bus,status;
	if(bootmenu_print()!=0)return 1;
	if(!args||ipcbus_value_set(args,"id",ipcbus_value_string("missing-e2e-entry"))<0){
		ipcbus_value_free(args);
		return 1;
	}
	if((bus=ipcbus_create())<0){ipcbus_value_free(args);return 1;}
	int r=ipcbus_call_method(bus,BOOTMGR_BUS_PATH,"Boot",args,&result);
	ipcbus_value_free(args);
	status=r<0?-errno:result.status;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(status!=-ENOENT){
		fprintf(stderr,"bootmenu app e2e: Boot returned %s\n",
			strerror(status<0?-status:EIO));
		return 1;
	}
	return 0;
}
#endif

static uint32_t bootmenu_app_extent(uint32_t wanted,uint32_t output,uint32_t dpi){
	uint32_t margin=shell_prefs_scale(BOOTMENU_APP_MARGIN,dpi);
	uint32_t room=output>margin*2U?output-margin*2U:output;
	wanted=shell_prefs_scale(wanted,dpi);
	return wanted<room?wanted:room;
}

/* True when this boot already showed the menu; otherwise records that it has. */
static bool bootmenu_already_shown(void){
	int fd=open(BOOTMENU_SHOWN_MARKER,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0644);
	if(fd<0)return errno==EEXIST;
	close(fd);
	return false;
}

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E"))return bootmenu_app_e2e();
#endif
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"startup",no_argument,NULL,'s'},
		{"timeout",required_argument,NULL,'t'},
		{"default",required_argument,NULL,'D'},
		{"order",required_argument,NULL,1},
		{"hidden",required_argument,NULL,2},
		{"next",required_argument,NULL,3},
		{"list",no_argument,NULL,'l'},
		{"help",no_argument,NULL,'h'},
		{0,0,0,0},
	};
	bootmenu_ui*ui=calloc(1,sizeof(*ui));
	if(!ui)return 1;
	*ui=(bootmenu_ui){
		.timeout=BOOTMENU_DEFAULT_TIMEOUT,
		.default_id=BOOTMENU_ID_AUXILIARYOS,
		.entries_watch=-1,
		.shown_watch=-1,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t output_dpi=0;
	bool startup=false;
	unsigned display=0;
	int option,r;
	while((option=getopt_long(argc,argv,"d:st:D:lh",options,NULL))!=-1){
		switch(option){
			case 1:strlcpy(ui->cli_order,optarg,sizeof(ui->cli_order));break;
			case 2:strlcpy(ui->cli_hidden,optarg,sizeof(ui->cli_hidden));break;
			case 3:strlcpy(ui->cli_next_id,optarg,sizeof(ui->cli_next_id));break;
			case 'd':
				if(bootmenu_parse_display(optarg,&display)<0)goto usage;
				break;
			case 's':startup=true;break;
			case 't':
				if(bootmenu_parse_int(optarg,-1,3600,&ui->timeout)<0)goto usage;
				break;
			case 'D':ui->default_id=optarg;break;
			case 'l':
				free(ui);
				return bootmenu_print();
			case 'h':
				free(ui);
				bootmenu_usage(argv[0]);
				return 0;
			default:goto usage;
		}
	}
	if(optind!=argc)goto usage;
	if(startup&&bootmenu_already_shown()){
		free(ui);
		return 0;
	}
	ui->cli_policy=(bootmenu_view_policy){
		.order=ui->cli_order[0]?ui->cli_order:NULL,
		.hidden=ui->cli_hidden[0]?ui->cli_hidden:NULL,
		.next_id=ui->cli_next_id[0]?ui->cli_next_id:NULL,
		.next_once=ui->cli_next_id[0],.next_cli=ui->cli_next_id[0],
	};
	{
		char order[BOOTMENU_TEXT_MAX*4U]={0},hidden[BOOTMENU_TEXT_MAX*4U]={0};
		char next_id[BOOTMENU_TEXT_MAX]={0};
		int loaded=bootmenu_policy_read_conf(
			gui_bus(),order,sizeof(order),hidden,sizeof(hidden),next_id,sizeof(next_id)
		);
		bootmenu_view_policy merged={0};
		if(loaded<0&&errno!=ENOENT)
			fprintf(stderr,"bootmenu: config: %s\n",strerror(errno));
		bootmenu_view_policy_merge(&merged,&ui->cli_policy,
			&(bootmenu_view_policy){
				.order=order[0]?order:NULL,.hidden=hidden[0]?hidden:NULL,
				.next_id=next_id[0]?next_id:NULL,
			});
		bootmenu_ui_policy_copy(&ui->policy,ui->policy_order,ui->policy_hidden,
			ui->policy_next_id,&merged);
	}
	if(!startup)ui->timeout=-1;
	setvbuf(stderr,NULL,_IONBF,0);
	(void)textdomain("bootmenu");
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(gui_window_output_caps(display,&caps)<0||!caps.width||!caps.height){
		fprintf(stderr,"bootmenu: output %u: %s\n",display,strerror(errno?errno:ENODEV));
		free(ui);
		return 1;
	}
	if(gui_window_output_dpi(display,&output_dpi)<0)output_dpi=0;
	ui->output=display;
	ui->width=caps.width,ui->height=caps.height;
	ui->dpi=shell_prefs_resolve_dpi(prefs.dpi,output_dpi);
	ui->app=!startup;
	if(ui->app){
		ui->width=bootmenu_app_extent(BOOTMENU_APP_WIDTH,caps.width,ui->dpi);
		ui->height=bootmenu_app_extent(BOOTMENU_APP_HEIGHT,caps.height,ui->dpi);
		ui->x=(int64_t)(caps.width-ui->width)/2;
		ui->y=(int64_t)(caps.height-ui->height)/2;
	}
	ui->theme=prefs.theme;
	ui->theme_pack=prefs.theme_pack;
	shell_prefs_set_ui_dpi(ui->dpi);
	r=bootmenu_ui_run(ui);
	if(r<0)fprintf(stderr,"bootmenu: %s\n",strerror(errno));
	bootmenu_ui_destroy(ui);
	free(ui);
	return r<0?1:0;
usage:
	free(ui);
	bootmenu_usage(argv[0]);
	return 2;
}
