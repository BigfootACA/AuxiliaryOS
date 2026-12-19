/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal mixer tool over the Linux ALSA control ioctl ABI. */
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<unistd.h>
#include<sound/asound.h>

static int find(const struct snd_ctl_elem_id*id,const char*name,
	const char*num){
	if(num)return atoi(num)-1;
	if(!name)return -1;
	for(unsigned i=0;i<32;i++)if(!strcmp(name,(const char*)id[i].name))
		return (int)i;
	return -1;
}

int main(int argc,char**argv){
	const char*card="1",*name=NULL,*value=NULL,*number=NULL;
	const char*action="list";
	char path[64];
	int fd,count=0;
	struct snd_ctl_elem_list list;
	struct snd_ctl_elem_id ids[32];
	struct snd_ctl_card_info info;
	int i=1;
	while(i<argc){
		if(!strcmp(argv[i],"-c")&&i+1<argc)card=argv[++i];
		else if(!strcmp(argv[i],"sget")||!strcmp(argv[i],"sset")){
			action=argv[i];
			if(i+1<argc)name=argv[++i];
			if(!strcmp(action,"sset")&&i+1<argc)value=argv[++i];
		}else if(!strcmp(argv[i],"numid")&&i+1<argc)number=argv[++i];
		i++;
	}
	snprintf(path,sizeof(path),"/dev/snd/controlC%s",card);
	if((fd=open(path,O_RDWR))<0){
		fprintf(stderr,"amixer: %s: %s\n",path,strerror(errno));
		return 1;
	}
	if(ioctl(fd,SNDRV_CTL_IOCTL_CARD_INFO,&info)<0)return 1;
	printf("Card %s '%s'/'%s'\n",card,(char*)info.id,(char*)info.name);
	memset(&list,0,sizeof(list));
	list.space=32;
	list.pids=ids;
	if(ioctl(fd,SNDRV_CTL_IOCTL_ELEM_LIST,&list)<0){
		fprintf(stderr,"amixer: list: %s\n",strerror(errno));
		return 1;
	}
	count=(int)list.used<32?(int)list.used:32;
	for(int index=0;index<count;index++){
		struct snd_ctl_elem_info elem;
		struct snd_ctl_elem_value val;
		memset(&elem,0,sizeof(elem));
		elem.id=ids[index];
		if(ioctl(fd,SNDRV_CTL_IOCTL_ELEM_INFO,&elem)<0)continue;
		memset(&val,0,sizeof(val));
		val.id=ids[index];
		if(ioctl(fd,SNDRV_CTL_IOCTL_ELEM_READ,&val)<0)continue;
		printf("Simple mixer control '%s',%u\n",(char*)ids[index].name,
			ids[index].index);
		printf("  Mono: %ld [%ld - %ld] [%s]\n",val.value.integer.value[0],
			elem.value.integer.min,elem.value.integer.max,
			(char*)ids[index].name);
		if(!strcmp(action,"sget")&&(index==find(ids,name,number)))
			printf("amixer: value=%ld\n",val.value.integer.value[0]);
		if(!strcmp(action,"sset")&&(index==find(ids,name,number))){
			long wanted=value?strtol(value,NULL,10):0;
			val.value.integer.value[0]=wanted;
			if(ioctl(fd,SNDRV_CTL_IOCTL_ELEM_WRITE,&val)<0){
				fprintf(stderr,"amixer: write: %s\n",strerror(errno));
				return 1;
			}
			printf("amixer: value=%ld\n",wanted);
		}
	}
	close(fd);
	return 0;
}
