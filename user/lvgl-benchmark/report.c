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
	puts(line),fflush(stdout);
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

static bool slow_common(const lvgl_bench_scene_result*scene){
	return scene->valid&&scene->fps<20&&scene->effective_weight>=10;
}

static bool visible(const lvgl_bench_scene_result*scene,const char*mode){
	return strcmp(mode,"slow")?true:slow_common(scene);
}

static const char*report_status(const lvgl_bench_report*report,unsigned visible){
	if(!report->valid)return "no-samples";
	if(!strcmp(report->mode,"slow")&&!visible)return "no-slow-cases";
	return "ok";
}

static void scene_line(const lvgl_bench_scene_result*scene){
	if(!scene->valid){
		emitf("%-36s %6s %6s %7s %6s %11s %11s %11s %7u",
			scene->name,scene->opa?"opa":"norm","N/A","N/A","N/A",
			"N/A","N/A","N/A",scene->samples);
		return;
	}
	emitf("%-36s %6s %6u %7u %6u%% %6u %11llu %11llu %11llu %7u",
		scene->name,scene->opa?"opa":"norm",scene->weight,
		scene->effective_weight,scene->cpu_percent,scene->fps,
		(unsigned long long)scene->render_us,(unsigned long long)scene->flush_us,
		(unsigned long long)scene->total_us,scene->samples);
}

void lvgl_bench_report_text(const lvgl_bench_report*report){
	unsigned count=0,valid=0;
	uint64_t cpu=0,fps=0,render_us=0,flush_us=0,weight=0,weighted=0;
	uint32_t normal=0,opa=0;
	unsigned normal_count=0;
	for(unsigned i=0;i<report->count;i++){
		const lvgl_bench_scene_result*scene=&report->scenes[i];
		if(!visible(scene,report->mode))continue;
		count++;
		if(!scene->valid)continue;
		valid++;
		cpu+=scene->cpu_percent,fps+=scene->fps;
		render_us+=scene->render_us,flush_us+=scene->flush_us;
		weight+=scene->effective_weight;
		weighted+=(uint64_t)scene->fps*scene->effective_weight;
		if(scene->opa)opa+=scene->fps;
		else normal+=scene->fps,normal_count++;
	}
	emitf("status %s",report_status(report,count));
	emitf("backend %s (requested %s, %u draw units), %ux%u, %u pass(es), mode %s",
		report->backend,report->requested_backend,report->draw_units,
		report->width,report->height,report->repeats,report->mode);
	if(!strcmp(report->mode,"slow")){
		emit("Slow but common cases");
		if(!count)emit("All good");
	}else emit("All cases");
	emit("scene                                mode weight   effwt    CPU%    FPS"
		"    render_us    flush_us     total_us samples");
	for(unsigned i=0;i<report->count;i++)
		if(visible(&report->scenes[i],report->mode))scene_line(&report->scenes[i]);
	if(valid){
		char opa_speed[16];
		if(normal_count)snprintf(opa_speed,sizeof(opa_speed),"%u%%",
			(opa*100U+normal/2)/normal);
		else snprintf(opa_speed,sizeof(opa_speed),"N/A");
		emitf("%-36s %6s %6s %7s %6u%% %6u %11llu %11llu %11llu"
			" weighted FPS=%u opa speed=%s",
			"Selected cases avg.","","","",cpu/valid,fps/valid,
			(unsigned long long)(render_us/valid),(unsigned long long)(flush_us/valid),
			(unsigned long long)(render_us/valid+flush_us/valid),
			weight?(uint32_t)((weighted+weight/2)/weight):0,opa_speed);
	}else emit("Selected cases avg.                  N/A    N/A"
			"         N/A         N/A         N/A         N/A"
			" weighted FPS=N/A opa speed=N/A");
}

static cJSON*scene_json(const lvgl_bench_scene_result*scene){
	cJSON*node=cJSON_CreateObject();
	if(!node)return NULL;
	cJSON_AddNumberToObject(node,"index",scene->index);
	cJSON_AddStringToObject(node,"name",scene->name);
	cJSON_AddBoolToObject(node,"opa",scene->opa);
	cJSON_AddBoolToObject(node,"valid",scene->valid);
	cJSON_AddNumberToObject(node,"weight",scene->weight);
	cJSON_AddNumberToObject(node,"effective_weight",scene->effective_weight);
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
	unsigned count=0,valid=0;
	uint64_t cpu=0,fps=0,render_us=0,flush_us=0,weight=0,weighted=0;
	uint64_t runtime_us=0,frames=0;
	uint32_t normal=0,opa=0;
	unsigned normal_count=0;
	int result=-1;
	if(!root||!scenes||!total||!path){errno=ENOMEM;goto out;}
	for(unsigned i=0;i<report->count;i++){
		const lvgl_bench_scene_result*scene=&report->scenes[i];
		if(!visible(scene,report->mode))continue;
		count++;
		if(!scene->valid)continue;
		valid++;
		cpu+=scene->cpu_percent,fps+=scene->fps;
		render_us+=scene->render_us,flush_us+=scene->flush_us;
		runtime_us+=scene->runtime_us,frames+=scene->frames;
		weight+=scene->effective_weight;
		weighted+=(uint64_t)scene->fps*scene->effective_weight;
		if(scene->opa)opa+=scene->fps;
		else normal+=scene->fps,normal_count++;
	}
	snprintf(version,sizeof(version),"%d.%d.%d",LVGL_VERSION_MAJOR,
		LVGL_VERSION_MINOR,LVGL_VERSION_PATCH);
	cJSON_AddStringToObject(root,"schema","auxiliaryos-lvgl-benchmark-v2");
	cJSON_AddStringToObject(root,"status",report_status(report,count));
	cJSON_AddStringToObject(root,"lvgl_version",version);
	cJSON_AddStringToObject(root,"mode",report->mode);
	cJSON_AddStringToObject(root,"backend",report->backend);
	cJSON_AddStringToObject(root,"backend_requested",report->requested_backend);
	cJSON_AddNumberToObject(root,"draw_units",report->draw_units);
	cJSON_AddNumberToObject(root,"width",report->width);
	cJSON_AddNumberToObject(root,"height",report->height);
	cJSON_AddNumberToObject(root,"repeats",report->repeats);
	for(unsigned i=0;i<report->count;i++){
		cJSON*scene=NULL;
		if(!visible(&report->scenes[i],report->mode))continue;
		scene=scene_json(&report->scenes[i]);
		if(!scene||!cJSON_AddItemToArray(scenes,scene)){cJSON_Delete(scene);goto out;}
	}
	if(valid){
		cJSON_AddNumberToObject(total,"cpu_percent",cpu/valid);
		cJSON_AddNumberToObject(total,"cpu_us_per_frame",frames?runtime_us/frames:0);
		cJSON_AddNumberToObject(total,"fps",fps/valid);
		cJSON_AddNumberToObject(total,"weighted_fps",
			weight?(uint32_t)((weighted+weight/2)/weight):0);
		if(normal_count)cJSON_AddNumberToObject(total,"opa_speed_percent",
			(opa*100U+normal/2)/normal);
		else cJSON_AddNullToObject(total,"opa_speed_percent");
		cJSON_AddNumberToObject(total,"render_us",render_us/valid);
		cJSON_AddNumberToObject(total,"flush_us",flush_us/valid);
		cJSON_AddNumberToObject(total,"total_us",render_us/valid+flush_us/valid);
	}else{
		cJSON_AddNullToObject(total,"cpu_percent");
		cJSON_AddNullToObject(total,"cpu_us_per_frame");
		cJSON_AddNullToObject(total,"fps");
		cJSON_AddNullToObject(total,"weighted_fps");
		cJSON_AddNullToObject(total,"opa_speed_percent");
		cJSON_AddNullToObject(total,"render_us");
		cJSON_AddNullToObject(total,"flush_us");
		cJSON_AddNullToObject(total,"total_us");
	}
	cJSON_AddNumberToObject(total,"elapsed_ms",report->elapsed_ms);
	cJSON_AddItemToObject(root,"scenes",scenes),scenes=NULL;
	cJSON_AddItemToObject(root,"total",total),total=NULL;
	if(!(text=cJSON_Print(root))){errno=ENOMEM;goto out;}
	if(!(file=fopen(path,"w")))goto out;
	if(fwrite(text,1,strlen(text),file)!=strlen(text)){errno=EIO;goto out;}
	if(fclose(file)){file=NULL;goto out;}
	file=NULL,result=0;
	emitf("JSON written to %s",path);
out:
	if(file)fclose(file);
	free(text);
	cJSON_Delete(total),cJSON_Delete(scenes),cJSON_Delete(root);
	return result;
}
