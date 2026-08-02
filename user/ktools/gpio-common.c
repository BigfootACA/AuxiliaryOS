/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

int ktool_gpio_open_chip(const char*chip){
	char path[64];
	uint64_t number;
	int n;
	if(!chip||!*chip){errno=EINVAL;return -1;}
	if(strchr(chip,'/')){
		if(strlcpy(path,chip,sizeof(path))>=sizeof(path)){
			errno=ENAMETOOLONG;return -1;
		}
	}
	else if(!strncmp(chip,"gpiochip",8)){
		n=snprintf(path,sizeof(path),"/dev/%s",chip);
		if(n<0||(size_t)n>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	}else{
		if(!ktool_parse_u64(chip,&number,10)||number>0xfffff){errno=EINVAL;return -1;}
		n=snprintf(path,sizeof(path),"/dev/gpiochip%llu",(unsigned long long)number);
		if(n<0||(size_t)n>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	}
	return open(path,O_RDWR);
}

int ktool_gpio_chip_info(int fd,struct gpiochip_info*info){
	memzero(info,sizeof(*info));
	return ioctl(fd,GPIO_GET_CHIPINFO_IOCTL,info);
}

int ktool_gpio_line_info(int fd,uint32_t offset,struct gpio_v2_line_info*info){
	memzero(info,sizeof(*info));
	info->offset=offset;
	return ioctl(fd,GPIO_V2_GET_LINEINFO_IOCTL,info);
}

static int find_in_chip(int fd,const char*line,bool by_name,
	struct gpiochip_info*chip,struct gpio_v2_line_info*info,int*matches){
	uint64_t number;
	unsigned i;
	if(ktool_gpio_chip_info(fd,chip)<0)return -1;
	if(!by_name&&ktool_parse_u64(line,&number,0)){
		if(number>=chip->lines){errno=EINVAL;return -1;}
		if(ktool_gpio_line_info(fd,(uint32_t)number,info)<0)return -1;
		*matches=1;return 0;
	}
	*matches=0;
	for(i=0;i<chip->lines;i++){
		struct gpio_v2_line_info candidate;
		if(ktool_gpio_line_info(fd,i,&candidate)<0)return -1;
		if(strcmp(candidate.name,line))continue;
		if(!*matches)*info=candidate;
		(*matches)++;
	}
	if(!*matches){errno=ENOENT;return -1;}
	return 0;
}

int ktool_gpio_resolve(const char*chip,const char*line,
	bool by_name,bool strict,ktool_gpio_line*out){
	struct gpiochip_info chipinfo;
	struct gpio_v2_line_info lineinfo;
	int fd=-1,matches=0,total=0,found=-1;
	unsigned i;
	if(!line||!*line||!out){errno=EINVAL;return -1;}
	memzero(out,sizeof(*out)),out->fd=-1;
	if(chip){
		if((fd=ktool_gpio_open_chip(chip))<0)return -1;
		if(find_in_chip(fd,line,by_name,&chipinfo,&lineinfo,&matches)<0){close(fd);return -1;}
		if(strict&&matches!=1){close(fd);errno=ENOTUNIQ;return -1;}
		out->fd=fd,out->chip=chipinfo,out->info=lineinfo;
		return 0;
	}
	for(i=0;i<256;i++){
		char id[16];
		snprintf(id,sizeof(id),"%u",i);
		if((fd=ktool_gpio_open_chip(id))<0)continue;
		if(find_in_chip(fd,line,true,&chipinfo,&lineinfo,&matches)==0&&matches){
			total+=matches;
			if(found<0){found=fd;out->chip=chipinfo,out->info=lineinfo;continue;}
		}
		close(fd);
	}
	if(found<0){errno=ENOENT;return -1;}
	if(strict&&total!=1){close(found);errno=ENOTUNIQ;return -1;}
	out->fd=found;
	return 0;
}

int ktool_gpio_collect(char**names,unsigned count,const char*chip,
	bool by_name,bool strict,uint32_t*offsets,
	char display[][GPIO_MAX_NAME_SIZE],int*chipfd){
	ktool_gpio_line line;
	char chipname[GPIO_MAX_NAME_SIZE]={0};
	unsigned i;
	*chipfd=-1;
	for(i=0;i<count;i++){
		if(ktool_gpio_resolve(chip,names[i],by_name,strict,&line)<0)goto fail;
		if(i&&strcmp(chipname,line.chip.name)){
			close(line.fd),errno=EXDEV;goto fail;
		}
		if(!i){*chipfd=line.fd;strlcpy(chipname,line.chip.name,sizeof(chipname));}
		else close(line.fd);
		offsets[i]=line.info.offset;
		strlcpy(display[i],line.info.name[0]?line.info.name:names[i],GPIO_MAX_NAME_SIZE);
	}
	return 0;
	fail:
	if(*chipfd>=0)close(*chipfd),*chipfd=-1;
	return -1;
}

bool ktool_gpio_period(const char*text,uint64_t*usec){
	unsigned long long value,multiplier=1000;
	char*end;
	if(!text||!*text||*text=='-')return false;
	errno=0,value=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(!strcmp(end,"us"))multiplier=1;
	else if(!strcmp(end,"ms")||!*end)multiplier=1000;
	else if(!strcmp(end,"s"))multiplier=1000000;
	else if(!strcmp(end,"m"))multiplier=60000000;
	else return false;
	if(value>UINT64_MAX/multiplier)return false;
	if(usec)*usec=(uint64_t)value*multiplier;
	return true;
}

bool ktool_gpio_value(const char*text,bool*value){
	bool out;
	if(!strcmp(text,"1")||!strcmp(text,"active")||!strcmp(text,"on"))out=true;
	else if(!strcmp(text,"0")||!strcmp(text,"inactive")||!strcmp(text,"off"))out=false;
	else return false;
	if(value)*value=out;
	return true;
}

int ktool_gpio_request(int chipfd,const uint32_t*offsets,unsigned count,
	uint64_t flags,uint64_t values,const char*consumer,int*request_fd){
	struct gpio_v2_line_request request;
	unsigned i;
	if(!offsets||!count||count>GPIO_V2_LINES_MAX||!request_fd){errno=EINVAL;return -1;}
	memzero(&request,sizeof(request));
	for(i=0;i<count;i++)request.offsets[i]=offsets[i];
	request.num_lines=count,request.config.flags=flags;
	strlcpy(request.consumer,consumer?:ktool_name,sizeof(request.consumer));
	if(flags&GPIO_V2_LINE_FLAG_OUTPUT){
		request.config.num_attrs=1;
		request.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
		request.config.attrs[0].attr.values=values;
		request.config.attrs[0].mask=count==64?UINT64_MAX:(1ULL<<count)-1;
	}
	if(ioctl(chipfd,GPIO_V2_GET_LINE_IOCTL,&request)<0)return -1;
	*request_fd=request.fd;
	return 0;
}

const char*ktool_gpio_bias(uint64_t flags){
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_UP)return "pull-up";
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN)return "pull-down";
	if(flags&GPIO_V2_LINE_FLAG_BIAS_DISABLED)return "disabled";
	return "unknown";
}

const char*ktool_gpio_drive(uint64_t flags){
	if(flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)return "open-drain";
	if(flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE)return "open-source";
	return "push-pull";
}
