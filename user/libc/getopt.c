/*
 * getopt state and permutation behavior follow musl libc.
 * SPDX-License-Identifier: MIT
 */
#include<stdint.h>
#include<getopt.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<unistd.h>

char*optarg;
int optind=1;
int opterr=1;
int optopt;
int optreset;

static int optpos;

static void option_message(const char*program,const char*message,
	const char*option,size_t length){
	if(!opterr)return;
	if(program)write(STDERR_FILENO,program,strlen(program));
	write(STDERR_FILENO,message,strlen(message));
	write(STDERR_FILENO,option,length);
	write(STDERR_FILENO,"\n",1);
}

void getopt_reset(void){
	optarg=NULL;
	optreset=0;
	optpos=0;
	optind=1;
}

static void reset_if_requested(void){
	if(optind&& !optreset)return;
	optreset=0;
	optpos=0;
	optind=1;
}

int getopt(int argc,char*const argv[],const char*optstring){
	const char*spec;
	char*option;
	int value;
	reset_if_requested();
	optarg=NULL;
	if(optind>=argc||!argv[optind])return -1;
	option=argv[optind];
	if(option[0]!='-'){
		if(optstring[0]=='-'){
			optarg=option;
			optind++;
			return 1;
		}
		return -1;
	}
	if(!option[1])return -1;
	if(option[1]=='-'&&!option[2]){
		optind++;
		return -1;
	}
	if(!optpos)optpos=1;
	value=(unsigned char)option[optpos++];
	if(!option[optpos]){
		optind++;
		optpos=0;
	}
	if(*optstring=='+'||*optstring=='-')optstring++;
	spec=strchr(optstring,value);
	if(!spec||value==':'){
		optopt=value;
		if(*optstring!=':')option_message(argv[0],
			": unrecognized option: ",option+(optpos?optpos-1:strlen(option)-1),1);
		return '?';
	}
	if(spec[1]==':'){
		optarg=NULL;
		if(optpos){
			optarg=option+optpos;
			optind++;
			optpos=0;
		}else if(spec[2]!=':'){
			if(optind<argc&&argv[optind])optarg=argv[optind++];
			else{
				optopt=value;
				if(*optstring==':')return ':';
				option_message(argv[0],": option requires an argument: ",
					option+(strlen(option)-1),1);
				return '?';
			}
		}
	}
	return value;
}

static void permute(char*const argv[],int destination,int source){
	char**mutable=(char**)argv;
	char*value=mutable[source];
	for(int at=source;at>destination;at--)mutable[at]=mutable[at-1];
	mutable[destination]=value;
}

static int getopt_long_core(int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex,bool long_only){
	bool colon=optstring[*optstring=='+'||*optstring=='-']==':';
	char*argument,*end,*start;
	int count=0,match=-1;
	optarg=NULL;
	if(longopts&&argv[optind][0]=='-'&&
	   ((long_only&&argv[optind][1]&&argv[optind][1]!='-')||
	    (argv[optind][1]=='-'&&argv[optind][2]))){
		start=argv[optind]+1;
		if(*start=='-')start++;
		for(int at=0;longopts[at].name;at++){
			const char*name=longopts[at].name;
			end=start;
			while(*end&&*end!='='&&*end==*name)end++,name++;
			if(*end&&*end!='=')continue;
			argument=end;
			match=at;
			if(!*name){count=1;break;}
			count++;
		}
		if(count==1&&long_only&&argument==start+1&&
		   strchr(optstring,(unsigned char)*start))count++;
		if(count==1){
			const struct option*selected=&longopts[match];
			optind++;
			if(*argument=='='){
				if(selected->has_arg==no_argument){
					optopt=selected->val;
					if(!colon)option_message(argv[0],
						": option does not take an argument: ",selected->name,
						strlen(selected->name));
					return '?';
				}
				optarg=argument+1;
			}else if(selected->has_arg==required_argument){
				if(optind>=argc||!(optarg=argv[optind])){
					optopt=selected->val;
					if(colon)return ':';
					option_message(argv[0],": option requires an argument: ",
						selected->name,strlen(selected->name));
					return '?';
				}
				optind++;
			}
			if(longindex)*longindex=match;
			if(selected->flag){
				*selected->flag=selected->val;
				return 0;
			}
			return selected->val;
		}
		if(argv[optind][1]=='-'){
			optopt=0;
			if(!colon)option_message(argv[0],count?
				": option is ambiguous: ":": unrecognized option: ",start,
				strlen(start));
			optind++;
			return '?';
		}
	}
	return getopt(argc,argv,optstring);
}

static int getopt_long_impl(int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex,bool long_only){
	int skipped,resumed,result;
	reset_if_requested();
	if(optind>=argc||!argv[optind])return -1;
	skipped=optind;
	if(*optstring!='+'&&*optstring!='-'){
		int at;
		for(at=optind;at<argc&&argv[at];at++)
			if(argv[at][0]=='-'&&argv[at][1])break;
		if(at>=argc||!argv[at])return -1;
		optind=at;
	}
	resumed=optind;
	result=getopt_long_core(argc,argv,optstring,longopts,longindex,long_only);
	if(resumed>skipped){
		int count=optind-resumed;
		for(int at=0;at<count;at++)permute(argv,skipped+at,resumed+at);
		optind=skipped+count;
	}
	return result;
}

int getopt_long(int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex){
	return getopt_long_impl(argc,argv,optstring,longopts,longindex,false);
}

int getopt_long_only(int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex){
	return getopt_long_impl(argc,argv,optstring,longopts,longindex,true);
}
