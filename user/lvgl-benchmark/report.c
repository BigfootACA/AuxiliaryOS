/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"report.h"
#include<cJSON.h>
#include<lvgl.h>
#include<errno.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<unistd.h>

static void emit(const char*line){
	int fd=socket(AF_UNIX,SOCK_DGRAM,0);
	struct sockaddr_un address={.sun_family=AF_UNIX,.sun_path="/dev/log"};
	char message[512];
	puts(line);
	fflush(stdout);
	if(fd<0)return;
	snprintf(message,sizeof(message),"<30>lvgl-benchmark: %s",line);
	(void)sendto(fd,message,strlen(message),0,(struct sockaddr*)&address,sizeof(address));
	close(fd);
}

static void emitf(const char*format,...){
	char line[512];
	va_list args;
	va_start(args,format);
	vsnprintf(line,sizeof(line),format,args);
	va_end(args);
	emit(line);
}

static void scene_line(const lvgl_bench_scene_result*scene){
	if(!scene->valid){
		emitf("%-32s %6s %6s %11s %11s %11s %7u",
			scene->name,"N/A","N/A","N/A","N/A","N/A",scene->samples);
		return;
	}
	emitf("%-32s %5u%% %6u %11llu %11llu %11llu %7u",
		scene->name,scene->cpu_percent,scene->fps,
		(unsigned long long)scene->render_us,
		(unsigned long long)scene->flush_us,
		(unsigned long long)scene->total_us,scene->samples);
}

void lvgl_bench_report_text(const lvgl_bench_report*report){
	emitf("backend %s (requested %s, %u draw units), %ux%u, %u pass(es)",
		report->backend,report->requested_backend,report->draw_units,
		report->width,report->height,report->repeats);
	emit("scene                              CPU%    FPS    render_us    flush_us     total_us samples");
	for(unsigned i=0;i<report->count;i++)scene_line(&report->scenes[i]);
	if(report->valid)
		emitf("%-32s %5u%% %6u %11llu %11llu %11llu elapsed=%llu ms",
			"All scenes avg.",report->cpu_percent,report->fps,
			(unsigned long long)report->render_us,
			(unsigned long long)report->flush_us,
			(unsigned long long)report->total_us,(unsigned long long)report->elapsed_ms);
	else emit("All scenes avg.                  N/A    N/A         N/A         N/A         N/A");
}

static cJSON*scene_json(const lvgl_bench_scene_result*scene){
	cJSON*node=cJSON_CreateObject();
	if(!node)return NULL;
	cJSON_AddNumberToObject(node,"index",scene->index);
	cJSON_AddStringToObject(node,"name",scene->name);
	cJSON_AddBoolToObject(node,"valid",scene->valid);
	cJSON_AddNumberToObject(node,"samples",scene->samples);
	cJSON_AddNumberToObject(node,"cpu_percent",scene->cpu_percent);
	cJSON_AddNumberToObject(node,"cpu_us_per_frame",scene->cpu_us_per_frame);
	cJSON_AddNumberToObject(node,"fps",scene->fps);
	cJSON_AddNumberToObject(node,"render_us",scene->render_us);
	cJSON_AddNumberToObject(node,"flush_us",scene->flush_us);
	cJSON_AddNumberToObject(node,"total_us",scene->total_us);
	return node;
}

int lvgl_bench_report_json(const lvgl_bench_report*report,const char*path){
	cJSON*root=cJSON_CreateObject();
	cJSON*scenes=cJSON_CreateArray();
	cJSON*total=cJSON_CreateObject();
	char version[32],*text=NULL;
	FILE*file=NULL;
	int result=-1;
	if(!root||!scenes||!total||!path){errno=ENOMEM;goto out;}
	snprintf(version,sizeof(version),"%d.%d.%d",LVGL_VERSION_MAJOR,
		LVGL_VERSION_MINOR,LVGL_VERSION_PATCH);
	cJSON_AddStringToObject(root,"schema","auxiliaryos-lvgl-benchmark-v1");
	cJSON_AddStringToObject(root,"status",report->valid?"ok":"no-samples");
	cJSON_AddStringToObject(root,"lvgl_version",version);
	cJSON_AddStringToObject(root,"backend",report->backend);
	cJSON_AddStringToObject(root,"backend_requested",report->requested_backend);
	cJSON_AddNumberToObject(root,"draw_units",report->draw_units);
	cJSON_AddNumberToObject(root,"width",report->width);
	cJSON_AddNumberToObject(root,"height",report->height);
	cJSON_AddNumberToObject(root,"repeats",report->repeats);
	for(unsigned i=0;i<report->count;i++){
		cJSON*scene=scene_json(&report->scenes[i]);
		if(!scene||!cJSON_AddItemToArray(scenes,scene)){cJSON_Delete(scene);goto out;}
	}
	cJSON_AddNumberToObject(total,"cpu_percent",report->cpu_percent);
	cJSON_AddNumberToObject(total,"cpu_us_per_frame",report->cpu_us_per_frame);
	cJSON_AddNumberToObject(total,"fps",report->fps);
	cJSON_AddNumberToObject(total,"render_us",report->render_us);
	cJSON_AddNumberToObject(total,"flush_us",report->flush_us);
	cJSON_AddNumberToObject(total,"total_us",report->total_us);
	cJSON_AddNumberToObject(total,"elapsed_ms",report->elapsed_ms);
	cJSON_AddItemToObject(root,"scenes",scenes),scenes=NULL;
	cJSON_AddItemToObject(root,"total",total),total=NULL;
	if(!(text=cJSON_Print(root))){errno=ENOMEM;goto out;}
	if(!(file=fopen(path,"w")))goto out;
	if(fwrite(text,1,strlen(text),file)!=strlen(text)){errno=EIO;goto out;}
	if(fclose(file)){file=NULL;goto out;}
	file=NULL;
	result=0;
	emitf("JSON written to %s",path);
out:
	if(file)fclose(file);
	free(text);
	cJSON_Delete(total);
	cJSON_Delete(scenes);
	cJSON_Delete(root);
	return result;
}
