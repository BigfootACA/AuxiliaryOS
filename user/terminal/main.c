/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<getopt.h>
#include<sys/mount.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static terminal_ui terminal_ui_main;

static void terminal_ui_signal(int signal_number){
	(void)signal_number;
	terminal_ui_stopping=1;
	gui_window_interrupt();
}

static void terminal_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [--] [COMMAND [ARG]...]\n"
		"Run a command or serial port in a graphical terminal window.\n\n"
		"  -d, --display=INDEX       use output INDEX (default: 0)\n"
		"  -g, --geometry=COLSxROWS initial terminal geometry (default: 100x32)\n"
		"  -s, --scrollback=LINES   retained history rows (default: 1024)\n"
		"      --serial=PORT        open a serial port instead of a command\n"
		"      --baud=RATE          serial baud rate (default: 115200)\n"
		"  -h, --help               display this help and exit\n\n"
		"With no COMMAND, run /bin/sh. Shift+PageUp and Shift+PageDown scroll;\n"
		"Ctrl+Shift+C and Ctrl+Shift+V copy and paste the current selection;\n"
		"Ctrl+Shift+F searches retained terminal output.\n",
		name
	);
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int terminal_app_cap_probe(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	uint64_t caps;
	if(getuid()!=992||capget(&header,data)<0)return 1;
	caps=data[0].effective|(uint64_t)data[1].effective<<32;
	caps|=data[0].permitted|(uint64_t)data[1].permitted<<32;
	caps|=data[0].inheritable|(uint64_t)data[1].inheritable<<32;
	return caps?1:0;
}

static int terminal_app_e2e(int argc,char**argv){
	terminal_serial_settings settings;
	int restart_status=0;
	if(argc==2&&!strcmp(argv[1],"--e2e-cap-probe"))return terminal_app_cap_probe();
	if(argc==2&&!strcmp(argv[1],"--e2e-restart")){
		terminal_serial_settings_load(&settings);
		return settings.save_status&&settings.speed==115200U&&
			!strcmp(settings.port,"/dev/ttyS0")?0:1;
	}
	terminal_serial_settings_init(&settings);
	if(terminal_serial_settings_save(&settings)<0)return 1;
	{
		pid_t restart=fork();
		if(restart==0){
			char*const args[]={(char*)argv[0],(char*)"--e2e-restart",NULL};
			execv(argv[0],args);_exit(127);
		}
		if(restart<0||waitpid(restart,&restart_status,0)!=restart||
			!WIFEXITED(restart_status)||WEXITSTATUS(restart_status))return 1;
	}
	static char*const arguments[]={
		"/bin/sh","-c",
		"mkdir -p /tmp/terminal-e2e-mount && "
		"mount -t tmpfs tmpfs /tmp/terminal-e2e-mount && "
		"umount /tmp/terminal-e2e-mount",
		NULL,
	};
	struct winsize size={.ws_col=80,.ws_row=24};
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={{0}};
	pid_t child;
	int master=-1,status;
	if(capget(&header,data)<0||!(data[0].effective&(1U<<CAP_SYS_ADMIN))||
		prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,CAP_SYS_ADMIN,0,0)>0)return 1;
	child=terminal_posix_backend.spawn(NULL,&master,&size,"/bin/sh",arguments);
	if(child<0)return 1;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)){
		close(master);
		return 1;
	}
	close(master);
	return WEXITSTATUS(status);
}
#endif

static int terminal_parse_unsigned(
	const char*text,unsigned long maximum,unsigned long*value
){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||*end||parsed>maximum){errno=ERANGE;return -1;}
	*value=parsed;
	return 0;
}

static int terminal_parse_geometry(
	const char*text,size_t*columns,size_t*rows
){
	char*end;
	unsigned long width,height;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	width=strtoul(text,&end,10);
	if(errno||end==text||(*end!='x'&&*end!='X')||!end[1]){errno=EINVAL;return -1;}
	text=end+1;
	errno=0;
	height=strtoul(text,&end,10);
	if(errno||*end||!width||!height||width>TERMINAL_MAX_COLUMNS||height>TERMINAL_MAX_ROWS){
		errno=ERANGE;
		return -1;
	}
	*columns=(size_t)width,*rows=(size_t)height;
	return 0;
}

static int terminal_parse_options(
	int argc,char**argv,terminal_config*config
){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"geometry",required_argument,NULL,'g'},
		{"scrollback",required_argument,NULL,'s'},
		{"serial",required_argument,NULL,1000},
		{"baud",required_argument,NULL,1001},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:g:s:h",options,NULL))!=-1){
		unsigned long value;
		switch(option){
		case 'd':
			if(terminal_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&value)<0)return -1;
			config->output=(unsigned)value;
			break;
		case 'g':
			if(terminal_parse_geometry(optarg,&config->columns,&config->rows)<0)return -1;
			break;
		case 's':
			if(terminal_parse_unsigned(optarg,TERMINAL_MAX_SCROLLBACK,&value)<0)return -1;
			config->scrollback_rows=(size_t)value;
			break;
		case 1000:config->serial_port=optarg;break;
		case 1001:
			if(terminal_parse_unsigned(optarg,UINT32_MAX,&value)<0||
			   !terminal_serial_baud_valid((unsigned)value))return -1;
			config->serial_speed=(unsigned)value;
			break;
		case 'h':terminal_usage(argv[0]);return 1;
		default:return -1;
		}
	}
	return 0;
}

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E")){
		return terminal_app_e2e(argc,argv);
	}
#endif
	static char*default_arguments[]={"/bin/sh",NULL};
	terminal_config config={
		.backend=&terminal_posix_backend,
		.command="/bin/sh",
		.arguments=default_arguments,
		.columns=TERMINAL_DEFAULT_COLUMNS,
		.rows=TERMINAL_DEFAULT_ROWS,
		.scrollback_rows=TERMINAL_DEFAULT_SCROLLBACK,
		.serial_speed=TERMINAL_SERIAL_BAUD_DEFAULT,
	};
	terminal_ui*ui=&terminal_ui_main;
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int result,status=1,saved=0;
	result=terminal_parse_options(argc,argv,&config);
	if(result>0)return 0;
	if(result<0){terminal_usage(argv[0]);return 2;}
	if(optind<argc)config.command=argv[optind],config.arguments=argv+optind;
	if(config.serial_port&&(!terminal_serial_port_valid(config.serial_port)||
	   !terminal_serial_baud_valid(config.serial_speed))){
		fprintf(stderr,"terminal: invalid serial port or baud rate\n");
		return 2;
	}
	if(gui_wm_client_path(config.output,ui->wm_socket,sizeof(ui->wm_socket))<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	(void)gui_window_interrupt_open();
	if(signal(SIGINT,terminal_ui_signal)==SIG_ERR||signal(SIGTERM,terminal_ui_signal)==SIG_ERR){
		fprintf(stderr,"terminal: signal: %s\n",strerror(errno));
		return 1;
	}
	(void)textdomain("terminal");
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(terminal_app_init_model(&ui->app,&config)<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	dpi=aux_lv_app_output_dpi(config.output,prefs.dpi,&caps);
	shell_prefs_set_ui_dpi(dpi);
	ui->phone = shell_prefs_output_is_mobile(
		(shell_prefs_form_factor)caps.form_factor,
		caps.width, caps.height, caps.width_mm, caps.height_mm,
		prefs.mode
	);
	snprintf(ui->theme_pack,sizeof(ui->theme_pack),"%s",prefs.theme_pack);
	if(terminal_ui_open(ui,dpi,&caps,prefs.theme)<0||terminal_ui_start(ui)<0)saved=errno?:EIO;
	else if(terminal_ui_run(ui)<0)saved=errno;
	status=saved?1:terminal_app_exit_status(&ui->app);
	if(terminal_ui_close(ui)<0&&!saved)saved=errno,status=1;
	if(saved)fprintf(stderr,"terminal: %s\n",strerror(saved));
	return status;
}
