/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdio.h>
#include<string.h>

#include"../../apphost/window.h"

static uint32_t seen_dpi,seen_width,seen_height;

int aux_lv_app_run(const struct aux_lv_app_host*host){
	if(!host)return -1;
	seen_dpi=host->dpi;
	seen_width=host->width;
	seen_height=host->height;
	return 0;
}

int main(int argc,char**argv){
	struct aux_lv_app_host host={0};
	pkgd_activity activity={0};
	(void)argc,(void)argv;
	if(apphost_run_window(&host,&activity)<0){
		fprintf(
			stderr,"FAIL: pkgd window selftest: %s\n",
			strerror(errno?errno:EIO)
		);
		return 1;
	}
	if(seen_dpi!=260U||seen_width!=720U||seen_height!=560U){
		fprintf(
			stderr,
			"FAIL: pkgd window stayed at dpi=%u width=%u height=%u\n",
			seen_dpi,seen_width,seen_height
		);
		return 1;
	}
	puts("PASS: pkgd window selftest: dpi=260 width=720 height=560");
	return 0;
}
