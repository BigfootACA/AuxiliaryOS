/* What data/audio/policy.conf ships, for when the installed one cannot be read. */
static const audiod_policy policy_default={
	.master=80,
	.duck_percent=25,
	.classes={
		{.name="media",.priority=10,.mode=AUDIOD_FOCUS_PERMANENT},
		{.name="game",.priority=10,.mode=AUDIOD_FOCUS_PERMANENT},
		{.name="notification",.priority=20,.mode=AUDIOD_FOCUS_DUCK,.privileged=true},
		{.name="assistant",.priority=20,.mode=AUDIOD_FOCUS_TRANSIENT,.privileged=true},
		{.name="alarm",.priority=30,.mode=AUDIOD_FOCUS_TRANSIENT,.privileged=true},
		{.name="voice",.priority=40,.mode=AUDIOD_FOCUS_PERMANENT,.privileged=true},
		{.name="call",.priority=40,.mode=AUDIOD_FOCUS_PERMANENT,.privileged=true},
	},
	.nclasses=7,
	.routes={"headphone","hdmi","line-out","digital-out","speaker","unclassified"},
	.nroutes=6,
};

static const audiod_class*policy_class(const audiod_policy*policy,
	const char*name){
	for(unsigned i=0;i<policy->nclasses;i++)
		if(!strcmp(policy->classes[i].name,name))return &policy->classes[i];
	return NULL;
}

static char*policy_trim(char*text){
	char*end;
	while(*text==' '||*text=='\t')text++;
	end=text+strlen(text);
	while(end>text&&(end[-1]==' '||end[-1]=='\t'||end[-1]=='\r'||
	      end[-1]=='\n'))*--end=0;
	return text;
}

static bool policy_name(const char*name,size_t limit){
	size_t len=strlen(name);
	if(!len||len>=limit)return false;
	for(const char*p=name;*p;p++)
		if(!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||
		   *p=='-'||*p=='_'))return false;
	return true;
}

static bool policy_number(const char*text,int min,int max,int*value){
	char*end;
	long number;
	if(!*text)return false;
	errno=0;
	number=strtol(text,&end,10);
	if(errno||*end||number<min||number>max)return false;
	*value=(int)number;
	return true;
}

/* On failure policy is untouched and at says which line, 0 for none. */
static int policy_load(audiod_policy*policy,const char*path,unsigned*at){
	audiod_policy next={0};
	FILE*file=fopen(path,"r");
	char line[256];
	unsigned line_number=0;
	bool master=false,duck=false;
	int r=EINVAL;
	*at=0;
	if(!file)return errno;
	while(fgets(line,sizeof(line),file)){
		char *key,*value,*equal;
		line_number++;
		if(!strchr(line,'\n')&&!feof(file))goto fail;
		key=policy_trim(line);
		if(!*key||*key=='#')continue;
		equal=strchr(key,'=');
		if(!equal)goto fail;
		*equal++=0;
		key=policy_trim(key);
		value=policy_trim(equal);
		if(!strcmp(key,"master_volume")){
			if(master||!policy_number(value,0,100,&next.master))goto fail;
			master=true;
		}else if(!strcmp(key,"duck_percent")){
			if(duck||!policy_number(value,0,100,&next.duck_percent))goto fail;
			duck=true;
		}else if(!strncmp(key,"class.",6)){
			char*mode=strchr(value,',');
			char*access;
			int priority;
			audiod_class*class;
			if(!mode||next.nclasses==AUDIOD_MAX_CLASSES||
			   !policy_name(key+6,sizeof(next.classes[0].name))||
			   policy_class(&next,key+6))goto fail;
			*mode++=0;
			access=strchr(mode,',');
			if(!access)goto fail;
			*access++=0;
			access=policy_trim(access);
			mode=policy_trim(mode);
			if(!policy_number(policy_trim(value),0,1000,&priority))goto fail;
			class=&next.classes[next.nclasses++];
			strlcpy(class->name,key+6,sizeof(class->name));
			class->priority=(unsigned)priority;
			if(!strcmp(mode,"permanent"))class->mode=AUDIOD_FOCUS_PERMANENT;
			else if(!strcmp(mode,"transient"))class->mode=AUDIOD_FOCUS_TRANSIENT;
			else if(!strcmp(mode,"duck"))class->mode=AUDIOD_FOCUS_DUCK;
			else goto fail;
			if(!strcmp(access,"privileged"))class->privileged=true;
			else if(strcmp(access,"public"))goto fail;
		}else if(!strcmp(key,"route")){
			if(next.nroutes==AUDIOD_MAX_ROUTES||
			   !policy_name(value,sizeof(next.routes[0])))goto fail;
			for(unsigned i=0;i<next.nroutes;i++)
				if(!strcmp(next.routes[i],value))goto fail;
			strlcpy(next.routes[next.nroutes++],value,sizeof(next.routes[0]));
		}else goto fail;
	}
	if(ferror(file)){r=EIO;goto fail;}
	if(!master||!duck||!next.nroutes||!policy_class(&next,"media"))goto fail;
	fclose(file);
	*policy=next;
	return 0;
fail:
	*at=line_number;
	fclose(file);
	return r;
}
