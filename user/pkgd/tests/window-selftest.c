/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<fcntl.h>
#include<stdio.h>
#include<unistd.h>

#include"../../pkgd/launch.c"

static uint32_t seen_dpi,seen_width,seen_height;

int aux_lv_app_run(const struct aux_lv_app_host*host){
	if(!host)return -1;
	seen_dpi=host->dpi;
	seen_width=host->width;
	seen_height=host->height;
	return 0;
}

int main(int argc,char**argv){
	int fd;
	(void)argc,(void)argv;
	fd=open(
		"/tests/extpkg/fixtures/hello-world",
		O_RDONLY|O_DIRECTORY|O_CLOEXEC
	);
	if(fd<0||run_activity(
		fd,"apps/main.xml","hello-world.main"
	)<0){
		fprintf(
			stderr,"FAIL: pkgd window selftest: %s\n",
			strerror(errno?errno:EIO)
		);
		if(fd>=0)close(fd);
		return 1;
	}
	close(fd);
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
