/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "tty-stream-selftest"
#include"tty-stream-selftest-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tty/serial.h>
#include<kernel/tests/selftest.h>

unsigned tty_test_passed,tty_test_failed;

bool tty_test_check(bool success,const char*description){
	if(success)tty_test_passed++;
	else tty_test_failed++,log_error("FAIL: %s",description);
	return success;
}

static void raw_and_canonical(tty_test_fixture*fixture){
	static const uint8_t original[]={'a',27,'[','A','\t',0xc3,0xa9,'\r','b','\n'};
	static const uint8_t canonical[]={'a',27,'[','A','\t',0xc3,0xa9,'\n'};
	static const uint8_t edits[]={'o','l','d','\n','a','b',127,'c',21,'d','\n'};
	static const uint8_t eof[]={'x',4,'y','\n',4,'z','\n'};
	uint8_t buffer[32];
	size_t count=0;
	struct termios before={0},after={0};
	file_flag flags=fixture->files[0]->flags;
	tty_record first,second;
	tty_endpoint*from_file;
	file*ordinary=file_new();
	tty_rx_state state;
	tty_test_check(
		tty_endpoint_record_get(fixture->endpoints[0],&first)==0&&tty_endpoint_record_get(fixture->endpoints[1],&second)==0&&
		first.id!=second.id&&first.backend_id==second.backend_id&&first.input&&first.output&&first.connected&&second.connected,
		"logical aliases have distinct IDs and one physical input/output backend"
	);
	from_file=tty_endpoint_get_for_file(fixture->files[0]);
	tty_test_check(from_file==fixture->endpoints[0],"identify and pin the actual endpoint inherited through a Linux file");
	if(from_file)tty_endpoint_put(from_file);
	tty_test_check(tty_endpoint_get_for_file(NULL)==NULL,"unknown file is never fabricated into a TTY endpoint");
	if(ordinary){
		from_file=tty_endpoint_get_for_file(ordinary);
		tty_test_check(from_file==NULL,"a regular non-TTY file never receives a serial endpoint identity");
		if(from_file)tty_endpoint_put(from_file);
		file_unref(ordinary);
	}else tty_test_check(false,"allocate a non-TTY file identity fixture");
	tty_test_check(tty_test_get_termios(fixture,&before)==0,"snapshot real Linux termios through TCGETS");
	for(unsigned index=0;index<2;index++){
		fixture->wakes[index].active=true;
		tty_test_check(
			tty_rx_subscribe(fixture->endpoints[index],128,tty_test_wake_callback,&fixture->wakes[index],&fixture->subscriptions[index])==0,
			"subscribe an independent raw cursor on each alias"
		);
	}
	if(!fixture->subscriptions[0]||!fixture->subscriptions[1])return;
	tty_test_check(
		tty_test_feed(fixture,original,8)==0&&tty_test_wait_rx(fixture->subscriptions[0],8,0),
		"raw RX receives CR, escape and UTF-8 before termios conversion"
	);
	tty_test_check(
		tty_test_feed(fixture,original+8,2)==0&&tty_test_wait_rx(fixture->subscriptions[0],sizeof(original),0),
		"raw RX continues after a completed Linux canonical line without consuming it"
	);
	tty_test_check(tty_test_expect_raw(fixture->subscriptions[0],original,sizeof(original)),"first raw subscriber sees every original byte exactly once");
	tty_test_check(
		tty_rx_read(fixture->subscriptions[1],buffer,4,&count)==0&&count==4&&!memcmp(buffer,original,4),
		"second raw subscriber has its own partial cursor"
	);
	tty_test_check(tty_test_expect_raw(fixture->subscriptions[1],original+4,sizeof(original)-4),"consuming one raw subscriber never advances another");
	tty_test_check(
		file_read(fixture->files[0],buffer,2,&count)==0&&count==2&&!memcmp(buffer,canonical,2),
		"canonical partial read preserves unread bytes in the first line"
	);
	tty_test_check(tty_test_expect_line(fixture->files[0],canonical+2,sizeof(canonical)-2),"canonical read stops at its first newline");
	tty_test_check(tty_test_expect_line(fixture->files[1],"b\n",2),"a second alias consumes the following Linux line through the shared discipline");
	tty_test_check(tty_test_feed(fixture,"reset\n",6)==0&&tty_test_wait_rx(fixture->subscriptions[0],6,0),"queue bytes for subscriber-only reset");
	tty_test_check(tty_rx_reset(fixture->subscriptions[0])==0,"reset one subscriber without flushing the backend");
	tty_test_check(tty_test_expect_raw(fixture->subscriptions[1],"reset\n",6),"reset leaves the other subscriber's original bytes intact");
	tty_test_check(tty_rx_status(fixture->subscriptions[0],&state)==0&&!state.available&&!state.dropped,"reset clears only the owning FIFO and overflow count");
	tty_test_check(tty_test_expect_line(fixture->files[0],"reset\n",6),"reset preserves the independent Linux canonical cursor");
	tty_test_check(
		tty_test_feed(fixture,edits,sizeof(edits))==0&&tty_test_expect_raw(fixture->subscriptions[0],edits,sizeof(edits)),
		"raw stream retains original erase and kill bytes"
	);
	tty_test_check(tty_test_expect_raw(fixture->subscriptions[1],edits,sizeof(edits)),"editing does not alter another raw subscription");
	tty_test_check(tty_test_expect_line(fixture->files[0],"old\n",4),"editing a later line never erases an earlier completed line");
	tty_test_check(tty_test_expect_line(fixture->files[0],"d\n",2),"canonical erase and kill apply only to the active edit line");
	tty_test_check(
		tty_test_feed(fixture,eof,sizeof(eof))==0&&tty_test_expect_raw(fixture->subscriptions[0],eof,sizeof(eof)),
		"raw stream retains EOF characters without interpreting them"
	);
	tty_test_check(tty_test_expect_raw(fixture->subscriptions[1],eof,sizeof(eof)),"EOF boundaries remain independent of raw cursors");
	tty_test_check(tty_test_expect_line(fixture->files[0],"x",1),"nonempty EOF completes the current canonical input without an extra byte");
	tty_test_check(tty_test_expect_line(fixture->files[0],"y\n",2),"newline after EOF is a separate canonical read");
	tty_test_check(tty_test_expect_line(fixture->files[0],"",0),"empty EOF produces exactly one zero-length canonical read");
	tty_test_check(tty_test_expect_line(fixture->files[0],"z\n",2),"an EOF boundary cannot discard a later completed line");
	tty_test_check(
		tty_test_get_termios(fixture,&after)==0&&!memcmp(&before,&after,sizeof(before))&&fixture->files[0]->flags==flags,
		"raw subscribe/read/reset never changes the shared Linux termios or file flags"
	);
	tty_test_check(fixture->metrics.reader>0&&!fixture->metrics.multiple_readers,"one physical receive task serves both aliases and all subscribers");
	tty_test_check(fixture->wakes[0].calls>0&&fixture->wakes[1].calls>0,"raw readiness transitions invoke each preallocated wake callback");
}

static void overflow_and_output(tty_test_fixture*fixture){
	struct guarded_buffer{
		uint8_t before;
		uint8_t data[3];
		uint8_t after;
	}buffer={.before=0xa5,.after=0x5a};
	size_t count=0;
	unsigned wakes;
	struct termios original,raw;
	fixture->wakes[2].active=true;
	tty_test_check(
		tty_rx_subscribe(fixture->endpoints[0],3,tty_test_wake_callback,&fixture->wakes[2],&fixture->subscriptions[2])==0,
		"create a small bounded raw FIFO"
	);
	if(!fixture->subscriptions[2])return;
	tty_test_check(
		tty_test_feed(fixture,"123456\n",7)==0&&tty_test_wait_rx(fixture->subscriptions[2],3,4),
		"overflow reports only this subscriber's dropped new bytes"
	);
	tty_test_check(
		tty_rx_read(fixture->subscriptions[2],buffer.data,sizeof(buffer.data),&count)==0&&count==3&&!memcmp(buffer.data,"123",3)&&
		buffer.before==0xa5&&buffer.after==0x5a,
		"bounded FIFO read preserves neighboring canaries and retained byte order"
	);
	tty_test_check(
		tty_test_expect_raw(fixture->subscriptions[0],"123456\n",7)&&tty_test_expect_raw(fixture->subscriptions[1],"123456\n",7),
		"a small overflowing FIFO never loses another subscriber's bytes"
	);
	tty_test_check(tty_test_expect_line(fixture->files[0],"123456\n",7),"raw overflow never steals the Linux line");
	tty_test_check(tty_test_feed(fixture,"xyz\n",4)==0&&tty_test_wait_rx(fixture->subscriptions[2],3,5),"refill a previously drained bounded raw FIFO");
	tty_test_check(tty_rx_read(fixture->subscriptions[2],buffer.data,1,&count)==0&&count==1&&buffer.data[0]=='x',"partially consume a bounded FIFO");
	tty_test_check(tty_test_feed(fixture,"q",1)==0&&tty_test_wait_rx(fixture->subscriptions[2],3,5),"append after a partial read without losing retained bytes");
	tty_test_check(
		tty_rx_read(fixture->subscriptions[2],buffer.data,sizeof(buffer.data),&count)==0&&count==3&&!memcmp(buffer.data,"yzq",3)&&
		buffer.before==0xa5&&buffer.after==0x5a,
		"wrapped FIFO output preserves logical order and caller buffer boundaries"
	);
	tty_test_check(
		tty_test_expect_raw(fixture->subscriptions[0],"xyz\nq",5)&&tty_test_expect_raw(fixture->subscriptions[1],"xyz\nq",5),
		"wrap and partial reads remain private to the small subscriber"
	);
	tty_test_check(tty_test_expect_line(fixture->files[0],"xyz\n",4)&&tty_test_feed(fixture,"\n",1)==0,"finish the later Linux line after raw FIFO wrap");
	tty_test_check(
		tty_test_expect_raw(fixture->subscriptions[0],"\n",1)&&tty_test_expect_raw(fixture->subscriptions[1],"\n",1),
		"raw consumers retain the later newline independently"
	);
	tty_test_check(tty_test_expect_line(fixture->files[0],"q\n",2),"the wrapped raw FIFO never consumes a pending Linux edit line");
	wakes=__atomic_load_n(&fixture->wakes[2].calls,__ATOMIC_ACQUIRE);
	tty_rx_unsubscribe(fixture->subscriptions[2]);
	fixture->subscriptions[2]=NULL;
	__atomic_store_n(&fixture->wakes[2].active,false,__ATOMIC_RELEASE);
	tty_test_check(
		tty_test_feed(fixture,"z\n",2)==0&&tty_test_expect_raw(fixture->subscriptions[0],"z\n",2),
		"continue RX after synchronously unsubscribing a callback owner"
	);
	tty_test_check(
		tty_test_expect_raw(fixture->subscriptions[1],"z\n",2)&&tty_test_expect_line(fixture->files[0],"z\n",2),
		"remaining raw and Linux consumers remain live after unsubscribe"
	);
	tty_test_check(fixture->wakes[2].calls==wakes&&!fixture->wakes[2].after_close,"unsubscribe drains callbacks before their context can be retired");
	tty_test_reset_output(fixture);
	tty_test_check(
		tty_endpoint_write(fixture->endpoints[0],true,"raw\n",4,&count)==0&&count==4&&fixture->metrics.last_write_flags==0&&
		fixture->metrics.output_size==4&&!memcmp(fixture->metrics.output,"raw\n",4),
		"raw output reaches the actual backend without Linux newline conversion flags"
	);
	tty_test_check(tty_endpoint_drain(fixture->endpoints[1])==0&&fixture->metrics.drains==1,"raw drain delegates to the backing driver's real operation");
	tty_test_reset_output(fixture);
	tty_test_check(
		file_write(fixture->files[0],"linux\n",6,&count)==0&&
		count==6&&fixture->metrics.last_write_flags==0&&
		fixture->metrics.output_size==7&&!memcmp(fixture->metrics.output,"linux\r\n",7),
		"Linux output retains its original termios newline conversion policy"
	);
	tty_test_check(
		tty_test_get_termios(fixture,&original)==0,
		"snapshot terminal settings before selecting shell raw mode"
	);
	raw=original;
	raw.c_iflag&=~(IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|ICRNL|IXON|IXOFF|IXANY);
	raw.c_oflag&=~OPOST;
	raw.c_cflag&=~(CSIZE|PARENB);
	raw.c_cflag|=CS8;
	raw.c_lflag&=~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
	raw.c_cc[VMIN]=1;
	raw.c_cc[VTIME]=0;
	if(!tty_test_check(
		tty_test_set_termios(fixture,&raw)==0,
		"select shell raw mode on the serial terminal"
	))return;
	tty_test_reset_output(fixture);
	tty_test_check(
		file_write(fixture->files[0],"shell\n",6,&count)==0&&count==6&&
		fixture->metrics.output_size==6&&!memcmp(fixture->metrics.output,"shell\n",6),
		"raw shell output keeps its explicit line endings"
	);
	tty_test_reset_output(fixture);
	tty_test_check(
		serial_print(fixture->backend,"kernel log line\r\n")==17&&
		fixture->metrics.output_size==17&&
		!memcmp(fixture->metrics.output,"kernel log line\r\n",17),
		"kernel log output stays CRLF while the shell has the terminal in raw mode"
	);
	tty_test_reset_output(fixture);
	tty_test_check(
		serial_print(fixture->backend,"kernel log line\n")==16&&
		fixture->metrics.output_size==17&&
		!memcmp(fixture->metrics.output,"kernel log line\r\n",17),
		"the serial core expands kernel log LF independently of terminal settings"
	);
	tty_test_check(
		tty_test_set_termios(fixture,&original)==0,
		"restore terminal settings after raw-mode coverage"
	);
}

static void removal(tty_test_fixture*fixture){
	tty_test_backing*backing=fixture->backing;
	tty_record record;
	tty_rx_state state;
	tty_endpoint*stale;
	uint8_t byte;
	size_t count;
	uint64_t generation=tty_inventory_generation();
	bool waiting=false;
	selftest_wait_loop("TTY receiver enters the backend RX wait queue"){
		if(__atomic_load_n(&fixture->metrics.waiters,__ATOMIC_ACQUIRE)){
			waiting=true;
			break;
		}
		task_msleep(1);
	}
	if(!tty_test_check(waiting,"receiver is actually blocked in a backend RX wait before removal"))return;
	spinlock_lock(&backing->lock);
	backing->hold_cancel=true;
	spinlock_unlock(&backing->lock);
	tty_test_check(
		driver_call_remove(fixture->backend)==EBUSY&&fixture->backend->status==DEVICE_REMOVING&&fixture->metrics.removes==0,
		"removal publishes REMOVING and refuses hardware teardown while RX backing is active"
	);
	tty_test_check(selftest_wait_completion(&backing->cancel_entered)==0,"backend cancellation wakes the real receiver into its pinned drain phase");
	tty_test_check(
		fixture->backing==backing&&fixture->backend->data==backing&&fixture->metrics.active&&!fixture->metrics.removes,
		"cancelled backing allocation remains owned while its return is deliberately held"
	);
	tty_test_check(tty_inventory_generation()>generation,"disconnect advances TTY inventory generation");
	stale=tty_endpoint_get_by_id(fixture->ids[0]);
	tty_test_check(stale==NULL,"removed logical IDs cannot acquire new endpoint pins");
	if(stale)tty_endpoint_put(stale);
	tty_test_check(tty_endpoint_record_get(fixture->endpoints[0],&record)==ENODEV,"existing endpoint pins report disconnection without keeping hardware live");
	complete_all(&backing->cancel_release);
	if(!tty_test_check(tty_test_remove(fixture)==0,"retry removes hardware after cancelled receiver and backing calls drain"))return;
	tty_test_check(
		fixture->metrics.removes==1&&!fixture->metrics.removed_while_active&&!fixture->backing&&!fixture->backend->data&&
		fixture->metrics.cancels>0&&!fixture->metrics.bad_cancel_status,
		"backing data is freed exactly once after cancellation observes release-published REMOVING"
	);
	device_mem_free_all(fixture->backend);
	free(fixture->backend);
	fixture->backend=NULL;
	tty_test_check(
		tty_endpoint_write(fixture->endpoints[0],true,"x",1,&count)==ENODEV&&tty_endpoint_drain(fixture->endpoints[1])==ENODEV,
		"detached endpoints never dereference the freed physical device or backing"
	);
	tty_test_check(
		(file_poll(fixture->files[0],NULL)&POLLHUP)&&file_read(fixture->files[0],&byte,1,&count)==ENODEV,
		"existing Linux file references outlive unplug safely and expose hangup"
	);
	tty_test_check(
		tty_rx_status(fixture->subscriptions[0],&state)==0&&state.disconnected&&tty_rx_read(fixture->subscriptions[0],&byte,1,&count)==ENODEV,
		"detached raw subscriptions retain safe metadata after hardware allocation is freed"
	);
	tty_test_check(tty_rx_wait(fixture->subscriptions[0],1000)==ENODEV,"raw wait returns disconnection without dereferencing removed backing");
	stale=tty_endpoint_get_for_file(fixture->files[0]);
	tty_test_check(stale==NULL,"an old detached file cannot fabricate a newly published logical endpoint");
	if(stale)tty_endpoint_put(stale);
}

static int tty_stream_selftest(void){
	tty_test_fixture*fixture=zalloc(sizeof(*fixture));
	tty_test_fixture*replacement=NULL;
	tty_endpoint*stale;
	size_t count;
	unsigned writes;
	uint64_t old_id=0,old_backend=0;
	tty_test_passed=tty_test_failed=0;
	if(!tty_test_check(fixture!=NULL,"allocate a lifetime-stable TTY fixture"))goto done;
	if(tty_test_check(tty_test_fixture_create(fixture)==0,"register a fake serial backend and two real Linux TTY aliases")){
		old_id=fixture->ids[1];
		old_backend=fixture->backend_id;
		raw_and_canonical(fixture);
		if(fixture->subscriptions[0]&&fixture->subscriptions[1]){
			tty_test_wait_queue(fixture);
			overflow_and_output(fixture);
			removal(fixture);
		}
	}
	if(!fixture->backend){
		replacement=zalloc(sizeof(*replacement));
		if(tty_test_check(replacement&&tty_test_fixture_create(replacement)==0,"republish TTY aliases while detached old files and subscriptions remain pinned")){
			stale=tty_endpoint_get_by_id(old_id);
			tty_test_check(
				replacement->ids[0]>old_id&&replacement->backend_id>old_backend&&stale==NULL,
				"re-registration receives new monotonic identities and never revives stale IDs"
			);
			if(stale)tty_endpoint_put(stale);
			writes=replacement->metrics.writes;
			tty_test_check(
				tty_endpoint_write(fixture->endpoints[0],true,"stale",5,&count)==ENODEV&&
				replacement->metrics.writes==writes&&(file_poll(fixture->files[0],NULL)&POLLHUP),
				"old pinned objects cannot perform I/O on a replacement even if device memory is reused"
			);
		}
	}else{
		tty_test_check(false,"complete old hardware removal before replacement publication");
		stale=tty_endpoint_get_by_id(old_id);
		if(stale)tty_endpoint_put(stale);
	}
	if(replacement){
		if(tty_test_check(tty_test_fixture_destroy(replacement),"drain and dispose the re-registered fixture"))free(replacement);
	}
	if(tty_test_check(tty_test_fixture_destroy(fixture),"drain and release every first-fixture subscription, fd and endpoint"))free(fixture);
done:
	log_info("tty stream self test done: %u passed, %u failed",tty_test_passed,tty_test_failed);
	return tty_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(tty_stream,"tty-stream","TTY raw subscription and removal regressions",tty_stream_selftest,SELFTEST_DEFAULT);
