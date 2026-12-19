/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/gfx2d-client.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

static void gfx2d_arg(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,value);
}

static int gfx2d_begin(gui_window_client*client,ipcbus_writer*w){
	if(!client||!client->id){errno=ENOTCONN;return -1;}
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	gfx2d_arg(w,"client",client->id);
	return 0;
}

static int gfx2d_call(gui_window_client*client,const char*method,
	ipcbus_writer*w,gui_window_answer*answer){
	return gui_window_client_call_writer(client,method,w,answer);
}

static int gfx2d_release(gui_window_client*client,uint32_t id){
	ipcbus_writer w;
	gui_window_answer answer={0};
	int r,saved;
	if(gfx2d_begin(client,&w)<0)return -1;
	gfx2d_arg(&w,"bo",id);
	r=gfx2d_call(client,"BoRelease",&w,&answer);
	saved=errno;
	gui_window_answer_release(client,&answer);
	if(r){errno=saved;return -1;}
	return 0;
}

static int gfx2d_bo(gui_window_client*client,const ipcbus_shm_ref*shm,
	uint32_t width,uint32_t height,uint32_t stride,uint32_t format,gui_gfx_bo*out){
	gui_gfx_bo bo={.width=width,.height=height,.format=format,.shm.fd=-1};
	gui_window_answer answer={0};
	ipcbus_writer w;
	int64_t id,row;
	int saved;
	if(!out){errno=EINVAL;return -1;}
	if(gfx2d_begin(client,&w)<0)return -1;
	gfx2d_arg(&w,"width",width);
	gfx2d_arg(&w,"height",height);
	gfx2d_arg(&w,"stride",stride);
	gfx2d_arg(&w,"format",format);
	if(shm){
		ipcbus_write_key(&w,"shm");
		ipcbus_write_shm(&w,shm->fd,shm->offset,shm->size,shm->writable);
	}
	if(gfx2d_call(client,shm?"BoImport":"BoCreate",&w,&answer)<0){
		saved=errno;
		gui_window_answer_release(client,&answer);
		errno=saved;
		return -1;
	}
	if(!ipcbus_view_int(ipcbus_view_get(answer.value,"bo"),&id)||id<=0||id>UINT32_MAX||
		!ipcbus_view_int(ipcbus_view_get(answer.value,"stride"),&row)||row<=0||row>UINT32_MAX){
		gui_window_answer_release(client,&answer);
		errno=EPROTO;
		return -1;
	}
	bo.id=id,bo.stride=row;
	if(shm){
		bo.shm=*shm;
		bo.shm.fd=dup(shm->fd);
	}else if(ipcbus_view_take_shm(ipcbus_view_get(answer.value,"shm"),&bo.shm)<0){
		bo.shm.fd=-1;
	}
	saved=errno;
	gui_window_answer_release(client,&answer);
	if(bo.shm.fd<0){errno=saved;goto fail;}
	if(ipcbus_shm_map(&bo.shm,bo.shm.writable,&bo.cpu)<0)goto fail;
	*out=bo;
	return 0;
fail:
	saved=errno;
	if(bo.shm.fd>=0)(void)close(bo.shm.fd);
	(void)gfx2d_release(client,bo.id);
	errno=saved;
	return -1;
}

int gui_gfx2d_bo_create(gui_window_client*client,uint32_t w,uint32_t h,
	uint32_t stride,uint32_t format,gui_gfx_bo*out){
	return gfx2d_bo(client,NULL,w,h,stride,format,out);
}

int gui_gfx2d_bo_import(gui_window_client*client,const ipcbus_shm_ref*shm,
	uint32_t w,uint32_t h,uint32_t stride,uint32_t format,gui_gfx_bo*out){
	if(!shm){errno=EINVAL;return -1;}
	return gfx2d_bo(client,shm,w,h,stride,format,out);
}

int gui_gfx2d_bo_release(gui_window_client*client,gui_gfx_bo*bo){
	int saved=0;
	if(!bo||!bo->id){errno=EINVAL;return -1;}
	if(gfx2d_release(client,bo->id)<0)saved=errno;
	if(bo->cpu)(void)ipcbus_shm_unmap(&bo->shm,bo->cpu);
	if(bo->shm.fd>=0)(void)close(bo->shm.fd);
	*bo=(gui_gfx_bo){.shm.fd=-1};
	if(saved){errno=saved;return -1;}
	return 0;
}

int gui_gfx2d_record(gui_gfx2d_list*list,const struct gfx2d_cmd*op){
	if(!list||!op||op->op>=GFX2D_OP_COUNT){errno=EINVAL;return -1;}
	if(list->count>=GFX2D_MAX_OPS){errno=E2BIG;return -1;}
	if(list->count==list->capacity){
		size_t capacity=list->capacity?list->capacity*2:16;
		struct gfx2d_cmd*ops=realloc(list->ops,capacity*sizeof(*ops));
		if(!ops)return -1;
		list->ops=ops,list->capacity=capacity;
	}
	list->ops[list->count++]=*op;
	return 0;
}

void gui_gfx2d_reset(gui_gfx2d_list*list){
	if(list)list->count=0;
}

void gui_gfx2d_fini(gui_gfx2d_list*list){
	if(!list)return;
	free(list->ops);
	*list=(gui_gfx2d_list){0};
}

int gui_gfx2d_available(gui_window_client*client,bool*available){
	ipcbus_writer w;
	gui_window_answer answer={0};
	int64_t version;
	if(!available){errno=EINVAL;return -1;}
	*available=false;
	if(gfx2d_begin(client,&w)<0)return -1;
	int r=gfx2d_call(client,"Gfx2dInfo",&w,&answer),saved=errno;
	if(!r){
		ipcbus_view engines=ipcbus_view_get(answer.value,"engines");
		if(!ipcbus_view_int(ipcbus_view_get(answer.value,"version"),&version)||version!=GFX2D_ABI_VERSION)
			r=-1,saved=EPROTO;
		else for(size_t i=0;i<ipcbus_view_count(engines);i++){
			ipcbus_view engine=ipcbus_view_at(engines,i);
			int64_t caps,formats;
			bool validated=false;
			if(ipcbus_view_bool(ipcbus_view_get(engine,"validated"),&validated)&&validated&&
				ipcbus_view_int(ipcbus_view_get(engine,"version"),&version)&&version==GFX2D_ABI_VERSION&&
				ipcbus_view_int(ipcbus_view_get(engine,"caps"),&caps)&&(caps&GFX2D_CAP_ALL)==GFX2D_CAP_ALL&&
				ipcbus_view_int(ipcbus_view_get(engine,"formats"),&formats)&&
				(formats&(1ULL<<FORMAT_BGRA8888))&&(formats&(1ULL<<FORMAT_A8)))
				*available=true;
		}
	}
	gui_window_answer_release(client,&answer);
	errno=saved;
	return r;
}

static int gfx2d_commands(gui_window_client *client, const gui_gfx2d_list *list,
	gui_window_client *acquire, uint64_t point, uint64_t *release,
	bool check_only, bool preflight)
{
	ipcbus_writer w;
	gui_window_answer answer={0};
	int64_t seq;
	bool valid;
	int result,saved;
	size_t size;
	if(!client||!list||!list->ops||!list->count||list->count>GFX2D_MAX_OPS||(!check_only&&!release)||
		(!acquire&&point)||(acquire&&(!acquire->id||strcmp(client->path,acquire->path)))){
		errno=EINVAL;return -1;
	}
	if(gfx2d_begin(client,&w)<0)return -1;
	size=list->count*sizeof(*list->ops);
	if(size>65536U){
		if(client->scratch.fd<0||client->scratch.size<size||!client->scratch_mapping){
			size_t cap=(size+65535U)&~65535U;
			void*data=NULL;
			int nfd=ipcbus_shm_create("gfx2d-commands",cap,&data);
			if(nfd<0)goto fail;
			if(client->scratch_mapping)
				(void)munmap(client->scratch_mapping,(size_t)client->scratch.size);
			if(client->scratch.fd>=0)(void)close(client->scratch.fd);
			client->scratch=(ipcbus_shm_ref){.fd=nfd,.size=cap,.writable=true};
			client->scratch_mapping=data;
		}
		memcpy(client->scratch_mapping,list->ops,size);
		ipcbus_write_key(&w,"ops_shm");
		ipcbus_write_shm(&w,client->scratch.fd,0,size,false);
	}else{
		ipcbus_write_key(&w,"ops");
		ipcbus_write_blob(&w,list->ops,size);
	}
	gfx2d_arg(&w,"version",GFX2D_ABI_VERSION);
	if (!check_only && preflight) {
		ipcbus_write_key(&w, "check");
		ipcbus_write_bool(&w, true);
	}
	if(acquire){
		gfx2d_arg(&w,"acquire_client",acquire->id);
		gfx2d_arg(&w,"acquire",(int64_t)point);
	}
	result=gfx2d_call(client,check_only?"Check":"Submit",&w,&answer);
	saved=errno;
	if(result<0||check_only){gui_window_answer_release(client,&answer);errno=saved;return result;}
	valid=ipcbus_view_int(ipcbus_view_get(answer.value,"seq"),&seq);
	gui_window_answer_release(client,&answer);
	if(!valid){errno=EPROTO;return -1;}
	*release=(uint64_t)seq;
	return 0;
fail:
	saved=errno;
	ipcbus_writer_fini(&w);
	errno=saved;
	return -1;
}

int gui_gfx2d_submit(gui_window_client*client,const gui_gfx2d_list*list,
	gui_window_client*acquire,uint64_t point,uint64_t*release){
	return gfx2d_commands(client, list, acquire, point, release, false, false);
}
int gui_gfx2d_submit_checked(gui_window_client *client,
	const gui_gfx2d_list *list, gui_window_client *acquire,
	uint64_t point, uint64_t *release)
{
	return gfx2d_commands(client, list, acquire, point, release, false, true);
}
int gui_gfx2d_check(gui_window_client*client,const gui_gfx2d_list*list){
	return gfx2d_commands(client, list, NULL, 0, NULL, true, false);
}

int gui_gfx2d_wait_stats(gui_window_client*client,uint64_t seq,int timeout,
	uint64_t*hardware,uint64_t*software){
	ipcbus_writer w;
	gui_window_answer answer={0};
	int64_t hw=0,sw=0;
	int saved;
	if(timeout< -1){errno=EINVAL;return -1;}
	if(gfx2d_begin(client,&w)<0)return -1;
	gfx2d_arg(&w,"seq",(int64_t)seq);
	gfx2d_arg(&w,"timeout",timeout);
	if(gfx2d_call(client,"Wait",&w,&answer)<0){
		saved=errno;
		gui_window_answer_release(client,&answer);
		errno=saved;
		return -1;
	}
	if(hardware||software){
		if(!ipcbus_view_int(ipcbus_view_get(answer.value,"hardware"),&hw)||
			!ipcbus_view_int(ipcbus_view_get(answer.value,"software"),&sw)){
			gui_window_answer_release(client,&answer);
			errno=EPROTO;return -1;
		}
		if(hardware)*hardware=(uint64_t)hw;
		if(software)*software=(uint64_t)sw;
	}
	gui_window_answer_release(client,&answer);
	return 0;
}

int gui_gfx2d_wait(gui_window_client*client,uint64_t seq,int timeout){
	return gui_gfx2d_wait_stats(client,seq,timeout,NULL,NULL);
}
