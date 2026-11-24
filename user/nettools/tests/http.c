/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../shared/http.h"
#include"tests.h"
#include<fcntl.h>
#include<poll.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

static int response_case(const char*raw,const http_request*request,bool strict,
	bool expected,const char*name){
	int pair[2],result=-1;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	bool pass;
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){free(reader);return 0;}
	if(http_write_all(pair[1],raw,strlen(raw))<0){close(pair[0]);close(pair[1]);return 0;}
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	result=http_response_read(reader,&response,&options);
	if(!result)result=http_response_validate(&response,request,strict);
	pass=expected?result==0:result<0;
	test_check(&(struct test_result){0},pass,name);
	http_response_free(&response);
	free(reader);
	close(pair[0]),close(pair[1]);
	return pass?0:1;
}

static int body_case(void){
	static const char raw[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	int pair[2],pipefd[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	char output[8]={0};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0||pipe(pipefd)<0){free(reader);return 1;}
	if(http_write_all(pair[1],raw,strlen(raw))<0)result=1;
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	if(!result&&http_response_read(reader,&response,&options)<0)result=1;
	if(!result&&http_response_validate(&response,NULL,true)<0)result=1;
	if(!result&&http_copy_exact(reader,pipefd[1],response.content_length)<0)result=1;
	close(pipefd[1]);
	if(!result&&read(pipefd[0],output,sizeof(output))!=5)result=1;
	if(!result&&memcmp(output,"hello",5))result=1;
	test_check(&(struct test_result){0},!result,"copy a fixed-length body exactly");
	http_response_free(&response);
	free(reader);
	close(pipefd[0]),close(pair[0]),close(pair[1]);
	return result;
}

static int truncated_case(void){
	static const char raw[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhi";
	int pair[2],pipefd[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0||pipe(pipefd)<0){
		free(reader);return 1;
	}
	if(http_write_all(pair[1],raw,strlen(raw))<0)result=1;
	shutdown(pair[1],SHUT_WR);
	connection.fd=pair[0],connection.timeout=1000;
	reader->connection=&connection;
	if(!result&&http_response_read(reader,&response,&options)<0)result=1;
	if(!result&&http_response_validate(&response,NULL,true)<0)result=1;
	if(!result&&http_copy_exact(reader,pipefd[1],response.content_length)>=0)result=1;
	close(pipefd[1]);
	test_check(&(struct test_result){0},!result,
		"reject a truncated fixed-length body");
	http_response_free(&response);
	free(reader);
	close(pipefd[0]),close(pair[0]),close(pair[1]);
	return result;
}

static int request_case(void){
	int pair[2],result=0;
	http_connection connection={0};
	http_url url={0};
	http_options options={.user_agent="http-test",.connect_timeout=1000,
		.read_timeout=1000};
	http_request request={.method="GET",.has_range=true,.range_start=5,
		.if_range="\"v1\""};
	char message[1024]={0};
	ssize_t length;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0)return 1;
	if(http_url_parse("https://example.test/object",&url)<0)result=1;
	connection.fd=pair[0],connection.timeout=1000;
	if(!result&&http_request_send(&connection,&url,&options,&request)<0)result=1;
	if(!result&&(length=read(pair[1],message,sizeof(message)-1))<=0)result=1;
	if(!result){
		message[length]=0;
		if(!strstr(message,"Range: bytes=5-\r\n")||
			!strstr(message,"If-Range: \"v1\"\r\n"))result=1;
	}
	test_check(&(struct test_result){0},!result,
		"send Range and strong If-Range together");
	http_url_free(&url);
	close(pair[0]),close(pair[1]);
	return result;
}

static int url_case(void){
	http_url base={0},redirect={0};
	int result=http_url_parse("https://example.test/a",&base);
	if(!result)result=http_redirect_url(&base,"/b",&redirect);
	if(!result&&!http_url_same_origin(&base,&redirect))result=1;
	http_url_free(&redirect);
	if(!result&&!http_redirect_url(&base,"https://other.test/b",&redirect)){
		if(http_url_same_origin(&base,&redirect))result=1;
	}
	http_url_free(&redirect);
	if(!result&&http_url_parse("https://example.test/a#fragment",&redirect)==0)result=1;
	test_check(&(struct test_result){0},!result,
		"parse URLs and identify same-origin redirects");
	http_url_free(&base),http_url_free(&redirect);
	return result;
}

static int deadline_case(void){
	int pair[2],result=0;
	http_connection connection={0};
	http_reader*reader=calloc(1,sizeof(*reader));
	http_response response={0};
	http_options options={.read_timeout=1000};
	if(!reader||socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){free(reader);return 1;}
	connection.fd=pair[0],connection.timeout=1000,
		connection.deadline_ms=http_now_ms()+20;
	reader->connection=&connection;
	if(http_response_read(reader,&response,&options)==0||errno!=ETIMEDOUT)result=1;
	test_check(&(struct test_result){0},!result,
		"stop a response read at its monotonic deadline");
	http_response_free(&response);
	free(reader);
	close(pair[0]),close(pair[1]);
	return result;
}

static int denied_addresses;

static bool deny_address(const struct sockaddr*address,socklen_t length,void*userdata){
	(void)address,(void)length,(void)userdata;
	denied_addresses++;
	return false;
}

static int address_policy_case(void){
	http_url url={0};
	http_options options={.connect_timeout=1000,.read_timeout=1000,
		.address_allowed=deny_address};
	http_connection connection={0};
	http_tls tls={0};
	int result;
	bool pass;
	denied_addresses=0;
	if(http_url_parse("http://127.0.0.1/",&url)<0)return 1;
	result=http_connection_open(&connection,&url,&options,&tls);
	pass=result<0&&denied_addresses&&errno==EACCES;
	http_connection_close(&connection),http_tls_free(&tls),http_url_free(&url);
	test_check(&(struct test_result){0},pass,
		"apply the egress address policy before connect");
	return pass?0:1;
}

static int slow_resolver(const char*host,const char*service,int family,
	http_address*addresses,size_t*count,void*userdata){
	(void)host,(void)service,(void)family,(void)addresses,(void)count,(void)userdata;
	sleep(1);
	errno=EHOSTUNREACH;
	return -1;
}

static int resolver_deadline_case(void){
	http_url url={0};
	http_options options={.connect_timeout=1000,.read_timeout=1000,
		.deadline_ms=http_now_ms()+25,.resolver=slow_resolver};
	http_connection connection={0};
	http_tls tls={0};
	bool pass=http_url_parse("https://slow-resolver.test/",&url)==0&&
		http_connection_open(&connection,&url,&options,&tls)<0&&errno==ETIMEDOUT;
	http_connection_close(&connection),http_tls_free(&tls),http_url_free(&url);
	test_check(&(struct test_result){0},pass,
		"terminate a resolver worker at the absolute attempt deadline");
	return pass?0:1;
}

static int redirect_limit_case(void){
	http_url base={0},redirect={0};
	char location[HTTP_URL_LIMIT+2];
	memset(location,'a',sizeof(location)-1),location[sizeof(location)-1]=0;
	bool pass=http_url_parse("https://example.test/a",&base)==0&&
		http_redirect_url(&base,location,&redirect)<0&&errno==EPROTO;
	http_url_free(&base),http_url_free(&redirect);
	test_check(&(struct test_result){0},pass,
		"reject an overlong untrusted Location value");
	return pass?0:1;
}

int test_http(void){
	struct test_result summary={0};
	http_request range={.method="GET",.has_range=true,.range_start=5,
		.if_range="\"v1\""};
	static const char valid[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	static const char weak[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"ETag: W/\"v1\"\r\n\r\nhello";
	static const char weak_partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: W/\"v1\"\r\n\r\nworld";
	static const char zero_partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 0\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v1\"\r\n\r\n";
	static const char redirect_300[]="HTTP/1.1 300 Multiple Choices\r\n"
		"Content-Length: 0\r\nLocation: /other\r\n\r\n";
	static const char not_modified[]="HTTP/1.1 304 Not Modified\r\n"
		"Content-Length: 0\r\n\r\n";
	static const char zero[]="HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
	static const char partial[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v1\"\r\n\r\nworld";
	static const char wrong_etag[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 5-9/10\r\n"
		"ETag: \"v2\"\r\n\r\nworld";
	static const char wrong_range[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 4-8/10\r\n"
		"ETag: \"v1\"\r\n\r\nworld";
	static const char unsolicited[]="HTTP/1.1 206 Partial Content\r\n"
		"Content-Length: 5\r\nContent-Range: bytes 0-4/10\r\n"
		"ETag: \"v1\"\r\n\r\nhello";
	static const char duplicate_length[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Content-Length: 5\r\n\r\nhello";
	static const char transfer_length[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n";
	static const char encoded[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
		"Content-Encoding: gzip\r\n\r\nhello";
	static const char overflow[]="HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551616\r\n\r\n";
	static const char short_body[]="HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhi";
	static const char retry[]="HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
	if(response_case(valid,NULL,true,true,"accept a fixed-length 200 response"))summary.failed++;
	else summary.passed++;
	if(response_case(weak,NULL,true,true,"accept a weak ETag on a one-shot 200 response"))summary.failed++;
	else summary.passed++;
	if(response_case(zero,NULL,true,true,"accept a zero-length response"))summary.failed++;
	else summary.passed++;
	if(response_case(partial,&range,true,true,"accept a matching 206 response"))summary.failed++;
	else summary.passed++;
	if(response_case(weak_partial,&range,true,false,"reject a weak ETag for a ranged response"))summary.failed++;
	else summary.passed++;
	if(response_case(zero_partial,&range,true,false,"reject a zero-length ranged response"))summary.failed++;
	else summary.passed++;
	if(response_case(wrong_etag,&range,true,false,"reject a 206 with a changed ETag"))summary.failed++;
	else summary.passed++;
	if(response_case(wrong_range,&range,true,false,"reject a 206 with a wrong range"))summary.failed++;
	else summary.passed++;
	if(response_case(unsolicited,NULL,true,false,"reject an unsolicited 206 response"))summary.failed++;
	else summary.passed++;
	if(response_case(duplicate_length,NULL,true,false,"reject duplicate Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(transfer_length,NULL,true,false,"reject Transfer-Encoding with Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(encoded,NULL,true,false,"reject a compressed response"))summary.failed++;
	else summary.passed++;
	if(response_case(overflow,NULL,true,false,"reject an overflowing Content-Length"))summary.failed++;
	else summary.passed++;
	if(response_case(retry,&range,true,false,"leave 416 for the caller's one-time retry"))summary.failed++;
	else summary.passed++;
	if(response_case(redirect_300,NULL,true,false,"reject a 300 response as a redirect"))summary.failed++;
	else summary.passed++;
	if(response_case(not_modified,NULL,true,false,"reject a 304 response as a download"))summary.failed++;
	else summary.passed++;
	(void)short_body;
	if(truncated_case())summary.failed++;else summary.passed++;
	if(body_case())summary.failed++;else summary.passed++;
	if(request_case())summary.failed++;else summary.passed++;
	if(url_case())summary.failed++;else summary.passed++;
	if(deadline_case())summary.failed++;else summary.passed++;
	if(address_policy_case())summary.failed++;else summary.passed++;
	if(resolver_deadline_case())summary.failed++;else summary.passed++;
	if(redirect_limit_case())summary.failed++;else summary.passed++;
	printf("http transport test: %s\n",summary.failed?"failed":"passed");
	return (int)summary.failed;
}
