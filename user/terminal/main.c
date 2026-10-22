/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/style.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static terminal_ui terminal_ui_main;

static void terminal_ui_signal(int signal_number){
	(void)signal_number;
	terminal_ui_stopping=1;
}

static void terminal_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [--] [COMMAND [ARG]...]\n"
		"Run a command in a graphical pseudo-terminal window.\n\n"
		"  -d, --display=INDEX       use output INDEX (default: 0)\n"
		"  -g, --geometry=COLSxROWS initial terminal geometry (default: 100x32)\n"
		"  -s, --scrollback=LINES   retained history rows (default: 1024)\n"
		"  -h, --help               display this help and exit\n\n"
		"With no COMMAND, run /bin/sh. Shift+PageUp and Shift+PageDown scroll;\n"
		"Ctrl+Shift+C and Ctrl+Shift+V copy and paste the current selection;\n"
		"Ctrl+Shift+F searches retained terminal output.\n",
		name
	);
}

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
		case 'h':terminal_usage(argv[0]);return 1;
		default:return -1;
		}
	}
	return 0;
}

int main(int argc,char**argv){
	static char*default_arguments[]={"/bin/sh",NULL};
	terminal_config config={
		.backend=&terminal_posix_backend,
		.command="/bin/sh",
		.arguments=default_arguments,
		.columns=TERMINAL_DEFAULT_COLUMNS,
		.rows=TERMINAL_DEFAULT_ROWS,
		.scrollback_rows=TERMINAL_DEFAULT_SCROLLBACK,
	};
	terminal_ui*ui=&terminal_ui_main;
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi,output_dpi=0;
	int result,status=1,saved=0;
	result=terminal_parse_options(argc,argv,&config);
	if(result>0)return 0;
	if(result<0){terminal_usage(argv[0]);return 2;}
	if(optind<argc)config.command=argv[optind],config.arguments=argv+optind;
	if(gui_wm_client_path(config.output,ui->wm_socket,sizeof(ui->wm_socket))<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	if(signal(SIGINT,terminal_ui_signal)==SIG_ERR||signal(SIGTERM,terminal_ui_signal)==SIG_ERR){
		fprintf(stderr,"terminal: signal: %s\n",strerror(errno));
		return 1;
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(terminal_app_init_model(&ui->app,&config)<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	dpi=aux_lv_app_output_dpi(config.output,prefs.dpi,&caps);
	if(gui_window_output_dpi(config.output,&output_dpi)<0)output_dpi=0;
	gui_style_set_output_dpi(output_dpi);
	shell_prefs_set_ui_dpi(dpi);
	if(terminal_ui_open(ui,dpi,&caps,prefs.theme)<0||terminal_ui_start(ui)<0)saved=errno?:EIO;
	else if(terminal_ui_run(ui)<0)saved=errno;
	status=saved?1:terminal_app_exit_status(&ui->app);
	if(terminal_ui_close(ui)<0&&!saved)saved=errno,status=1;
	if(saved)fprintf(stderr,"terminal: %s\n",strerror(saved));
	return status;
}
