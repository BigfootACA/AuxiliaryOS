#!/usr/bin/env python3
import importlib.util
import json
import socket
import threading
import time
import unittest
from contextlib import redirect_stderr
from io import StringIO
from pathlib import Path


PATH=Path(__file__).with_name('qemu-uas-hotplug.py')
SPEC=importlib.util.spec_from_file_location('qemu_uas_hotplug',PATH)
HOTPLUG=importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(HOTPLUG)


class QmpDeadlineTest(unittest.TestCase):
    def setUp(self):
        self.sockets=[]
        self.threads=[]
        self.stop=threading.Event()

    def tearDown(self):
        self.stop.set()
        for connection in self.sockets:
            connection.close()
        for thread in self.threads:
            thread.join(1)

    def pair(self):
        client,server=socket.socketpair()
        client.setblocking(False)
        server.setblocking(True)
        self.sockets.extend((client,server))
        return client,server

    def thread(self,target,*args):
        thread=threading.Thread(target=target,args=args,daemon=True)
        thread.start()
        self.threads.append(thread)
        return thread

    def test_slow_fragmented_greeting_uses_absolute_deadline(self):
        client,server=self.pair()

        def slow_greeting():
            for byte in b'{"QMP": {}}\n':
                if self.stop.wait(0.03):
                    return
                try:
                    server.send(bytes([byte]))
                except OSError:
                    return

        self.thread(slow_greeting)
        stream=HOTPLUG.QmpStream(client)
        start=time.monotonic()
        with self.assertRaises(TimeoutError):
            stream.readline(start+0.2,'slow greeting')
        self.assertLess(time.monotonic()-start,0.5)

    def test_continuous_events_cannot_extend_command_deadline(self):
        client,server=self.pair()

        def flood_events():
            try:
                server.send(b'{"QMP": {}}\n')
                while not self.stop.wait(0.02):
                    server.send(b'{"event":"STOP","data":{}}\n')
            except OSError:
                return

        self.thread(flood_events)
        stream=HOTPLUG.QmpStream(client)
        greeting=stream.readline(HOTPLUG.deadline_after(0.5),'greeting')
        self.assertIn(b'QMP',greeting)
        start=time.monotonic()
        with self.assertRaises(TimeoutError):
            HOTPLUG.command(stream,'qmp_capabilities',deadline=start+0.2)
        self.assertLess(time.monotonic()-start,0.5)

    def test_inspect_failure_stays_within_deadline(self):
        client,server=self.pair()

        def flood_events():
            try:
                server.send(b'{"QMP": {}}\n')
                while not self.stop.wait(0.02):
                    server.send(b'{"event":"RESUME","data":{}}\n')
            except OSError:
                return

        self.thread(flood_events)
        stream=HOTPLUG.QmpStream(client)
        stream.readline(HOTPLUG.deadline_after(0.5),'greeting')
        start=time.monotonic()
        with redirect_stderr(StringIO()):
            with self.assertRaises(TimeoutError):
                HOTPLUG.inspect(stream,'fault-test',start+0.2)
        self.assertLess(time.monotonic()-start,0.5)

    def test_buffered_reply_cannot_extend_deadline(self):
        client,server=self.pair()
        stream=HOTPLUG.QmpStream(client)
        stream.buffer.extend(b'{"return":0,"id":1}\n')
        with self.assertRaises(TimeoutError):
            stream.readline(time.monotonic()-0.01,'buffered reply')

    def test_successful_return_checks_deadline_after_parse(self):
        client,server=self.pair()

        def respond():
            try:
                request=json.loads(server.makefile('rb').readline())
                server.sendall((json.dumps(
                    {'return':'delayed','id':request['id']})+'\n').encode())
            except OSError:
                return

        class SlowJson:
            @staticmethod
            def loads(data):
                time.sleep(0.08)
                return json.loads(data)

            @staticmethod
            def dumps(value):
                return json.dumps(value)

        self.thread(respond)
        stream=HOTPLUG.QmpStream(client)
        start=time.monotonic()
        original=HOTPLUG.json
        HOTPLUG.json=SlowJson
        try:
            with self.assertRaises(TimeoutError):
                HOTPLUG.command(stream,'stop',deadline=start+0.03)
        finally:
            HOTPLUG.json=original
        self.assertTrue(stream.closed)

    def test_mismatched_response_id_closes_stream(self):
        client,server=self.pair()

        def respond():
            try:
                server.makefile('rb').readline()
                server.sendall(b'{"return":0,"id":999}\n')
            except OSError:
                return

        self.thread(respond)
        stream=HOTPLUG.QmpStream(client)
        with self.assertRaises(RuntimeError):
            HOTPLUG.command(stream,'stop')
        self.assertTrue(stream.closed)

    def test_late_inspect_reply_stops_later_commands(self):
        client,server=self.pair()

        def late_reply():
            try:
                request=json.loads(server.makefile('rb').readline())
                time.sleep(0.25)
                server.sendall((json.dumps(
                    {'return':'late','id':request['id']})+'\n').encode())
            except OSError:
                return

        thread=self.thread(late_reply)
        stream=HOTPLUG.QmpStream(client)
        start=time.monotonic()
        with redirect_stderr(StringIO()):
            with self.assertRaises(TimeoutError):
                HOTPLUG.inspect(stream,'late-test',start+0.1)
        thread.join(1)
        self.assertTrue(stream.closed)
        with self.assertRaises(RuntimeError):
            HOTPLUG.command(stream,'stop')


if __name__=='__main__':
    unittest.main()
