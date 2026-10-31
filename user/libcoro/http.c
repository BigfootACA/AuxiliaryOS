/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-http.h>
#include<coro-sync.h>
#include"private.h"

#define CORO_HTTP_CLIENTS_MAX 1024U

typedef struct coro_http{
	const coro_http_config*config;
	coro_scope*sessions;
	coro_channel*finished;
	size_t active;
}coro_http;

typedef struct coro_http_request{
	coro_http*http;
	coro_fd*client;
	struct sockaddr_storage peer;
	socklen_t peer_length;
}coro_http_request;

static int http_session(void*arg){
	coro_http_request*request=arg;
	int result=request->http->config->handle(request->client,
		(struct sockaddr*)&request->peer,request->peer_length,
		request->http->config->context);
	coro_fd_close(request->client);
	request->http->active--;
	(void)coro_channel_send(request->http->finished,&result,CORO_NEVER);
	free(request);
	return 0;
}

static int http_reap(coro_http*http,coro_deadline deadline){
	int result;
	return coro_channel_receive(http->finished,&result,deadline);
}

int coro_http_serve(coro_fd*listener,const coro_http_config*settings,
	coro_deadline deadline
){
	coro_loop*l=__coro_loop();
	if(!l||!l->current||!listener||listener->loop!=l||
	   !settings||!settings->handle||!settings->max_clients||
	   settings->max_clients>CORO_HTTP_CLIENTS_MAX||
	   (settings->stack_size&&(settings->stack_size<CORO_STACK_MIN||
	   settings->stack_size>CORO_STACK_MAX)))return __coro_fail(EINVAL);
	coro_http http={.config=settings};
	int result=0;
	http.sessions=coro_scope_open(CORO_NEVER);
	http.finished=coro_channel_create(settings->max_clients,sizeof(int));
	if(!http.sessions||!http.finished){result=errno;goto done;}
	for(;;){
		while(http_reap(&http,0)==0);
		if(errno==ECANCELED)break;
		if(errno!=ETIMEDOUT){result=errno;break;}
		if(http.active>=settings->max_clients){
			if(http_reap(&http,deadline)<0){
				if(errno==ECANCELED)break;
				result=errno;break;
			}
			continue;
		}
		coro_http_request*request=calloc(1,sizeof(*request));
		socklen_t length=sizeof(request->peer);
		if(!request){result=ENOMEM;break;}
		request->http=&http,request->peer_length=length;
		if(coro_accept(listener,(struct sockaddr*)&request->peer,
		   &request->peer_length,deadline,&request->client)<0){
			result=errno;
			free(request);
			if(result==ECANCELED){result=0;break;}
			coro_deadline now=coro_now(),retry=now+10000000ULL;
			if(deadline<=now)break;
			if(coro_sleep_until(deadline<retry?deadline:retry)<0){
				result=errno==ECANCELED?0:errno;break;
			}
			result=0;continue;
		}
		coro_options options={
			.name=settings->name?settings->name:"http client",
			.stack_size=settings->stack_size,.run_cancelled=1,
		};
		if(coro_spawn(http.sessions,&options,http_session,request,NULL)<0){
			result=errno;
			coro_fd_close(request->client);
			free(request);
			break;
		}
		http.active++;
	}
done:
	if(http.sessions){
		coro_scope_cancel(http.sessions);
		if(coro_scope_join(http.sessions)<0&&!result)result=errno;
		if(coro_scope_close(http.sessions)<0&&!result)result=errno;
	}
	if(http.finished)coro_channel_destroy(http.finished);
	return result?__coro_fail(result):0;
}
