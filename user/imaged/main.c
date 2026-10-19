/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"imaged.h"
#include<gui/image-client.h>
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static volatile sig_atomic_t imaged_stopping;

static void imaged_signal(int signal_number){
	(void)signal_number;
	imaged_stopping=1;
}

static void imaged_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Decode, scale and cache images for the desktop and share the pixels\n"
		"through System V shared memory.\n\n"
		"  -s, --socket=PATH    listen on PATH (default: %s)\n"
		"  -b, --budget=MIB     keep at most MIB of decoded pixels (default: %u)\n"
		"  -n, --entries=COUNT  keep at most COUNT images (default: %u)\n"
		"      --stats          print the running daemon's cache statistics and exit\n"
		"      --help           display this help and exit\n",
		name,IMAGED_SOCKET_DEFAULT,IMAGED_CACHE_BUDGET_DEFAULT/(1024U*1024U),
		IMAGED_CACHE_ENTRIES_DEFAULT
	);
}

static int imaged_parse_count(const char*text,unsigned long maximum,unsigned long*value){
	char*end;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	*value=strtoul(text,&end,10);
	if(errno||end==text||*end||!*value||*value>maximum){errno=EINVAL;return -1;}
	return 0;
}

static int imaged_print_stats(const char*socket_path){
	struct imaged_stats stats;
	if(gui_image_client_stats(socket_path,&stats)<0){
		fprintf(stderr,"imaged: %s: %s\n",socket_path,strerror(errno));
		return 1;
	}
	printf(
		"entries %llu bytes %llu budget %llu\n"
		"hits %llu misses %llu failures %llu evictions %llu\n",
		(unsigned long long)stats.entries,(unsigned long long)stats.bytes,
		(unsigned long long)stats.budget,(unsigned long long)stats.hits,
		(unsigned long long)stats.misses,(unsigned long long)stats.failures,
		(unsigned long long)stats.evictions
	);
	return 0;
}

int main(int argc,char**argv){
	enum{IMAGED_OPT_HELP=256,IMAGED_OPT_STATS};
	static const struct option options[]={
		{"socket",required_argument,NULL,'s'},
		{"budget",required_argument,NULL,'b'},
		{"entries",required_argument,NULL,'n'},
		{"stats",no_argument,NULL,IMAGED_OPT_STATS},
		{"help",no_argument,NULL,IMAGED_OPT_HELP},
		{NULL,0,NULL,0},
	};
	const char*socket_path=IMAGED_SOCKET_DEFAULT;
	unsigned long budget=IMAGED_CACHE_BUDGET_DEFAULT/(1024U*1024U);
	unsigned long entries=IMAGED_CACHE_ENTRIES_DEFAULT;
	imaged_cache cache;
	bool stats=false;
	int option,result;
	while((option=getopt_long(argc,argv,"s:b:n:",options,NULL))!=-1)switch(option){
	case 's':
		if(!optarg[0]){imaged_usage(argv[0]);return 2;}
		socket_path=optarg;
		break;
	case 'b':
		if(imaged_parse_count(optarg,4096U,&budget)<0){imaged_usage(argv[0]);return 2;}
		break;
	case 'n':
		if(imaged_parse_count(optarg,65536U,&entries)<0){imaged_usage(argv[0]);return 2;}
		break;
	case IMAGED_OPT_STATS:
		stats=true;
		break;
	case IMAGED_OPT_HELP:
		imaged_usage(argv[0]);
		return 0;
	default:
		imaged_usage(argv[0]);
		return 2;
	}
	if(optind!=argc){imaged_usage(argv[0]);return 2;}
	if(stats)return imaged_print_stats(socket_path);
	if(signal(SIGINT,imaged_signal)==SIG_ERR||signal(SIGTERM,imaged_signal)==SIG_ERR||
		signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		fprintf(stderr,"imaged: signal: %s\n",strerror(errno));
		return 1;
	}
	if(imaged_cache_init(&cache,entries,(uint64_t)budget*1024U*1024U,&imaged_default_source)<0){
		fprintf(stderr,"imaged: cache: %s\n",strerror(errno));
		return 1;
	}
	result=imaged_serve(socket_path,&cache,&imaged_stopping);
	if(result<0)fprintf(stderr,"imaged: %s: %s\n",socket_path,strerror(errno));
	/* Every segment the cache owns is removed; attached clients keep theirs. */
	imaged_cache_destroy(&cache);
	return result<0?1:0;
}
