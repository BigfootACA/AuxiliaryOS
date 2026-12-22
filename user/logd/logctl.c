/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<regex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static bool changed=true;
static bool json;
static bool done, use_regex;
static regex_t expression;
static unsigned long long match_limit, matches;

static void on_change(int bus,int sub,const ipcbus_message*m,void*opaque){
	(void)bus;(void)sub;(void)opaque;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST||m->type==IPCBUS_MSG_UP)changed=true;
}

static void print_record(const aux_log_record*r,void*opaque){
	char *line;

	(void)opaque;
	if (done)
		return;
	line = malloc(8192);
	if (!line)
		return;
	if ((json ? aux_log_json(r, line, 8192) :
		aux_log_format(r, line, 8192)) <= 0) {
		free(line);
		return;
	}
	if (use_regex && regexec(&expression, line, 0, NULL, 0) == REG_NOMATCH) {
		free(line);
		return;
	}
	fputs(line, stdout);
	if (match_limit && ++matches >= match_limit)
		done = true;
	free(line);
}

int logctl_main(int argc,char**argv){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	bool follow=false,clear=false;
	int option,bus,status=0;
	while ((option = getopt(argc, argv, "fCjl:t:p:s:u:b:e:m:h")) != -1) {
		switch (option) {
		case 'f':
			follow = true;
			break;
		case 'C':
			clear = true;
			break;
		case 'j':
			json = true;
			break;
		case 'u':
			q.unit = optarg;
			break;
		case 'b':
			q.boot = optarg;
			break;
		case 'e':
			if (use_regex)
				regfree(&expression);
			if (regcomp(&expression, optarg, REG_EXTENDED | REG_NOSUB))
				return 2;
			use_regex = true;
			break;
		case 'm': {
			char *end;

			errno = 0;
			match_limit = strtoull(optarg, &end, 10);
			if (errno || !optarg[0] || *end || !match_limit)
				return 2;
			break;
		}
		case 't':
			q.tag = optarg;
			break;
		case 's':
			q.source = optarg;
			break;
		case 'l':
		case 'p': {
			char *end;
			long n = strtol(optarg, &end, 10);

			if (!*optarg || *end || n < 0 ||
				n > (option == 'l' ? AUX_LOG_VERBOSE : INT32_MAX))
				return 2;
			if (option == 'l')
				q.level = n;
			else
				q.pid = n;
			break;
		}
		default:
			puts("Usage: logctl [-f] [-C] [-j] [-l LEVEL] [-t TAG]");
			puts("       [-p PID] [-s SOURCE] [-u UNIT] [-b BOOT_ID|0]");
			puts("       [-e REGEX] [-m COUNT]");
			return option == 'h' ? 0 : 2;
		}
	}
	if(optind!=argc)return 2;
	if((bus=ipcbus_create())<0){perror("logctl");return 1;}
	char boot[33];
	if(q.boot&&!strcmp(q.boot,"0")){
		ipcbus_result result={0};
		if(ipcbus_read_property(bus,AUX_LOG_PATH,"BootId",&result)<0){status=1;goto out;}
		const char*id=ipcbus_view_string(result.value,NULL);
		snprintf(boot,sizeof(boot),"%s",id?:"");
		ipcbus_result_release(bus,&result);
		q.boot=boot;
	}
	if(clear){
		ipcbus_result result={.timeout_ms=1000};
		if(ipcbus_call_method(bus,AUX_LOG_PATH,"Clear",NULL,&result)<0)status=1;
		else{status=result.status<0;ipcbus_result_release(bus,&result);}
		goto out;
	}
	if(follow&&ipcbus_subscribe(bus,AUX_LOG_PATH,"Follow",on_change,NULL)<0){status=1;goto out;}
	do{
		if(changed){
			changed=false;
			for (unsigned int page = 0; page < 64 && !done; page++) {
				uint64_t lost=0;
				int n=aux_log_read(bus,&q,print_record,NULL,&lost);
				if(n<0){
					if(follow&&(errno==ENOENT||errno==EPIPE||errno==ECONNRESET||errno==ETIMEDOUT)){
						changed=true;
						break;
					}
					perror("logctl: Read");status=1;goto out;
				}
				if(lost)fprintf(stderr,"logctl: %llu records overwritten\n",(unsigned long long)lost);
				if(n<16)break;
				changed=true;
			}
			fflush(stdout);
		}
		if (follow && !done) {
			if(ipcbus_poll(bus,1000)<0&&errno!=EINTR){status=1;break;}
			/* Also recovers from a notification lost while the daemon restarts. */
			changed=true;
		}
	} while (follow && !done);
out:
	if (use_regex)
		regfree(&expression);
	ipcbus_destroy(bus);
	return status;
}
