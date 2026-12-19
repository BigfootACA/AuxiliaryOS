/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../terminal/ui.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"uefi-dxe-load.h"
#include<termios.h>
#include<unistd.h>

static terminal_ui shell_ui;

int uefi_shell_worker(const char*path){
	int bus=ipcbus_create();
	if(bus<0)return 1;
	aux_efi_domain_request domain={.reserve_order=10};
	if(aux_efi_create(bus,&domain)<0){ipcbus_destroy(bus);return 1;}
	static uefi_dxe_config config;
	static uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX],text[UEFI_DXE_RESULT_MAX];
	struct termios saved,raw;
	bool restore=tcgetattr(0,&saved)==0;
	if(restore){raw=saved;cfmakeraw(&raw);(void)tcsetattr(0,TCSANOW,&raw);}
	uefi_dxe_config_init(&config);
	int status=1;
	if (!uefi_dxe_set_runtime(&config, domain.id, domain.generation, error, sizeof(error)) &&
	    !uefi_dxe_set_path(&config, path, error, sizeof(error)) &&
	    !uefi_dxe_load(bus, &config, &result, error, sizeof(error))) {
		uefi_dxe_format_result(&result, text, sizeof(text));
		puts(text);
		status = result.exit_code;
	} else {
		fprintf(stderr, "%s\r\n", error[0] ? error : _("Failed to start UEFI Shell"));
	}
	(void)aux_efi_terminate(bus, &domain);
	ipcbus_destroy(bus);
	if (status != 0 && getenv("UEFI_SHELL_INTERACTIVE")) {
		char ch;

		fprintf(stderr, "\r\n%s\r\n", _("Press Enter or close the window to exit."));
		fflush(stderr);
		(void)read(0, &ch, 1);
	}
	if (restore)
		(void)tcsetattr(0, TCSANOW, &saved);
	return status;
}

static void uefi_shell_signal(int signal_number){
	(void)signal_number;
	terminal_ui_stopping=1;
}

int uefi_shell_main(int argc,char**argv){
	char*arguments[]={"/kifs/bin/uefi-dxe-load","--shell-worker",
		argc>1?argv[1]:"/efi/Shell.efi",NULL};
	terminal_config config={
		.backend=&terminal_posix_backend,
		.command=arguments[0],
		.arguments=arguments,
		.columns=TERMINAL_DEFAULT_COLUMNS,
		.rows=TERMINAL_DEFAULT_ROWS,
		.scrollback_rows=TERMINAL_DEFAULT_SCROLLBACK,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int status=1,saved=0;
	if(gui_wm_client_path(config.output,shell_ui.wm_socket,
		sizeof(shell_ui.wm_socket))<0)return 1;
	if(signal(SIGINT,uefi_shell_signal)==SIG_ERR)return 1;
	(void)setenv("UEFI_SHELL_INTERACTIVE", "1", 1);
	(void)textdomain("uefi-dxe-load");
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(terminal_app_init_model(&shell_ui.app,&config)<0)return 1;
	dpi=aux_lv_app_output_dpi(config.output,prefs.dpi,&caps);
	shell_prefs_set_ui_dpi(dpi);
	shell_ui.phone=shell_prefs_mode_is_mobile(prefs.mode,caps.width,caps.height);
	snprintf(shell_ui.theme_pack,sizeof(shell_ui.theme_pack),"%s",prefs.theme_pack);
	if(terminal_ui_open(&shell_ui,dpi,&caps,prefs.theme)<0||
	   terminal_ui_start(&shell_ui)<0)saved=errno?:EIO;
	else if(terminal_ui_run(&shell_ui)<0)saved=errno;
	status=saved?1:terminal_app_exit_status(&shell_ui.app);
	if(terminal_ui_close(&shell_ui)<0&&!saved)saved=errno,status=1;
	if(saved)fprintf(stderr,"uefi-shell: %s\n",strerror(saved));
	return status;
}
