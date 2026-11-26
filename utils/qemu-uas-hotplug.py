#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
import json
import select
import socket
import sys
import time
from pathlib import Path


QMP_TIMEOUT=10.0
UAS_DEVICE='uas0-usb'
UAS_DISK='uas0'
UAS_MULTI_DISK='uas2'
UAS_MULTI_SERIAL='AUX-UAS-MULTI-LUN'
UAS_IMAGE_SUFFIX='/uas-lifecycle-0.img'
UAS_PARENT='/machine/peripheral/uas0-usb'


def deadline_after(timeout):
    return time.monotonic()+timeout


def remaining(deadline,label):
    left=deadline-time.monotonic()
    if left<=0:
        raise TimeoutError(f'QMP deadline expired while waiting for {label}')
    return left


class QmpStream:
    def __init__(self,sock):
        self.sock=sock
        self.buffer=bytearray()
        self.events=[]
        self.next_id=1
        self.closed=False

    def close(self):
        if self.closed:
            return
        self.closed=True
        try:
            self.sock.close()
        except OSError:
            pass

    def ensure_open(self,label):
        if self.closed:
            raise RuntimeError(f'QMP stream closed while waiting for {label}')

    def readline(self,deadline,label):
        while True:
            self.ensure_open(label)
            remaining(deadline,label)
            newline=self.buffer.find(b'\n')
            if newline>=0:
                remaining(deadline,label)
                line=bytes(self.buffer[:newline])
                del self.buffer[:newline+1]
                return line
            readable,_,_=select.select(
                [self.sock],[],[],remaining(deadline,label))
            if not readable:
                raise TimeoutError(
                    f'QMP deadline expired while waiting for {label}')
            try:
                chunk=self.sock.recv(4096)
            except BlockingIOError:
                continue
            if not chunk:
                raise RuntimeError(f'QMP closed while waiting for {label}')
            self.buffer.extend(chunk)

    def write(self,data,deadline,label):
        pending=memoryview(data)
        while pending:
            self.ensure_open(label)
            _,writable,_=select.select(
                [],[self.sock],[],remaining(deadline,label))
            if not writable:
                raise TimeoutError(
                    f'QMP deadline expired while sending {label}')
            try:
                sent=self.sock.send(pending)
            except BlockingIOError:
                continue
            if sent<=0:
                raise RuntimeError(f'QMP closed while sending {label}')
            pending=pending[sent:]


def command(stream,name,arguments=None,deadline=None):
    if deadline is None:
        deadline=deadline_after(QMP_TIMEOUT)
    request_id=stream.next_id
    stream.next_id+=1
    message={'execute':name,'arguments':arguments or {},'id':request_id}
    try:
        stream.write(json.dumps(message).encode()+b'\n',deadline,
                     f'command {name}')
        while True:
            remaining(deadline,f'response to {name}')
            response=json.loads(
                stream.readline(deadline,f'response to {name}').decode())
            remaining(deadline,f'processed response to {name}')
            if 'event' in response:
                stream.events.append(response)
                continue
            break
        if response.get('id')!=request_id:
            raise RuntimeError(
                f'QMP response id {response.get("id")} != {request_id}')
        remaining(deadline,f'return from {name}')
        if 'return' not in response:
            raise RuntimeError(response)
        return response['return']
    except Exception:
        stream.close()
        raise


def wait_device_deleted(stream,device_id,deadline):
    while True:
        pending=[]
        for event in stream.events:
            if event.get('event')=='DEVICE_DELETED':
                pending.append(event)
        stream.events=[event for event in stream.events
                       if event.get('event')!='DEVICE_DELETED']
        for event in pending:
            deleted=event.get('data',{})
            identifier=deleted.get('device') or deleted.get('id')
            if identifier and (identifier==device_id or
                               identifier.endswith(f'/{device_id}')):
                return deleted
        remaining(deadline,f'DEVICE_DELETED for {device_id}')
        event=json.loads(
            stream.readline(deadline,f'DEVICE_DELETED for {device_id}').decode())
        if event.get('event')!='DEVICE_DELETED':
            continue
        deleted=event.get('data',{})
        identifier=deleted.get('device') or deleted.get('id')
        if identifier and (identifier==device_id or
                           identifier.endswith(f'/{device_id}')):
            return deleted


def inspect(stream,label,deadline=None):
    if deadline is None:
        deadline=deadline_after(QMP_TIMEOUT*2)
    for name,arguments in (
        ('human-monitor-command', {'command-line': 'info usb'}),
        ('human-monitor-command', {'command-line': 'info block'}),
        ('query-pci', {}),
    ):
        remaining(deadline,f'inspect {name}')
        try:
            result=command(stream,name,arguments,deadline)
        except Exception as error:
            sys.stderr.write(
                f"qemu-uas-hotplug: {label} {name} failed: {error}\n")
            raise
        remaining(deadline,f'inspect {name} result')
        sys.stderr.write(
            f"qemu-uas-hotplug: {label} {name}={json.dumps(result)}\n")


def find_block_device(stream,label,deadline):
    result=command(stream,'query-block',{},deadline)
    sys.stderr.write(
        f"qemu-uas-hotplug: {label} query-block={json.dumps(result)}\n")
    for entry in result:
        if entry.get('device')==UAS_DISK or entry.get('qdev')==UAS_DISK or entry.get('node-name')==UAS_DISK:
            return entry
    raise RuntimeError(f'UAS block device {UAS_DISK} not found')


def find_named_block_device(stream,label,name,deadline):
    result=command(stream,'query-block',{},deadline)
    sys.stderr.write(
        f"qemu-uas-hotplug: {label} query-block={json.dumps(result)}\n")
    for entry in result:
        if entry.get('device')==name:
            return entry
    raise RuntimeError(f'UAS block device {name} not found')


def wait_for_log(log,strings,deadline):
    while True:
        try:
            text=Path(log).read_text(errors='ignore')
        except OSError:
            text=''
        for string in strings:
            if string in text:
                return string
        if time.monotonic()>=deadline:
            raise TimeoutError(f'log marker timeout: {strings}')
        time.sleep(min(0.1,remaining(deadline,'log marker')))


def connect(path,deadline):
    while True:
        connection=socket.socket(socket.AF_UNIX)
        try:
            connection.settimeout(remaining(deadline,'QMP connect'))
            connection.connect(path)
            connection.setblocking(False)
            return connection
        except (ConnectionRefusedError,FileNotFoundError,socket.timeout,TimeoutError):
            connection.close()
            if time.monotonic()>=deadline:
                raise
            time.sleep(0.1)


def main():
    log,socket_path=sys.argv[1:3]
    sys.stderr.write(f"qemu-uas-hotplug: socket={socket_path}\n")
    connection=connect(socket_path,deadline_after(10))
    sys.stderr.write("qemu-uas-hotplug: connected\n")
    stream=QmpStream(connection)
    try:
        json.loads(stream.readline(
            deadline_after(QMP_TIMEOUT),'greeting').decode())
        result=command(stream,'qmp_capabilities')
        sys.stderr.write(f"qemu-uas-hotplug: qmp_capabilities={json.dumps(result)}\n")
        marker=wait_for_log(log,('UAS hotremove remove','UAS hotremove abort',
                                 'UAS error complete','UAS tag-wrap complete',
                                 'UAS malformed complete',
                                 'UAS reset complete','UAS status-timeout complete',
                                 'UAS timeout complete','UAS timeout-cancel complete',
                                 'UAS disarm-cancel complete','UAS detach-cancel complete',
                                 'UAS hotremove-tmf remove'),
                            deadline_after(60))
        if marker.endswith('complete') and marker!='UAS hotremove complete':
            return
        if marker not in ('UAS hotremove remove','UAS hotremove-tmf remove'):
            raise RuntimeError('guest aborted before hot removal')
        block=find_block_device(stream,'before-remove',deadline_after(QMP_TIMEOUT*2))
        multi_block=find_named_block_device(
            stream,'before-remove',UAS_MULTI_DISK,deadline_after(QMP_TIMEOUT*2))
        result=command(stream,'device_del',{'id':block['qdev']})
        sys.stderr.write(f"qemu-uas-hotplug: device_del disk={json.dumps(result)}\n")
        result=command(stream,'device_del',{'id':UAS_DEVICE})
        sys.stderr.write(f"qemu-uas-hotplug: device_del usb={json.dumps(result)}\n")
        deleted=wait_device_deleted(stream,UAS_DEVICE,deadline_after(15))
        sys.stderr.write(f"qemu-uas-hotplug: device_deleted={json.dumps(deleted)}\n")
        wait_for_log(log,('UAS hotremove removed',),deadline_after(60))
        inspect(stream,'after-remove',deadline_after(QMP_TIMEOUT*2))
        time.sleep(1)
        result=command(stream,'device_add',{'driver':'usb-uas','id':UAS_DEVICE,
                                           'bus':'xhci.0'})
        sys.stderr.write(f"qemu-uas-hotplug: device_add usb={json.dumps(result)}\n")
        result=command(stream,'qom-set',{'path':UAS_PARENT,
                                        'property':'attached','value':True})
        sys.stderr.write(f"qemu-uas-hotplug: qom-set attached={json.dumps(result)}\n")
        image=block.get('inserted',{}).get('file') or block.get('image')
        if not image:
            raise RuntimeError(f'UAS block image missing: {block}')
        result=command(stream,'blockdev-add',{'driver':'raw','node-name':UAS_DISK,
                                             'file':{'driver':'file','filename':image}})
        sys.stderr.write(f"qemu-uas-hotplug: blockdev-add={json.dumps(result)}\n")
        result=command(stream,'device_add',{'driver':'scsi-hd','id':UAS_DISK,
                                           'bus':f'{UAS_DEVICE}.0',
                                           'drive':UAS_DISK,
                                           'serial':'AUX-UAS-TARGET'})
        sys.stderr.write(f"qemu-uas-hotplug: device_add disk={json.dumps(result)}\n")
        multi_image=multi_block.get('inserted',{}).get('file') or \
            multi_block.get('image')
        if not multi_image:
            raise RuntimeError(f'UAS multi-LUN image missing: {multi_block}')
        result=command(stream,'blockdev-add',
                       {'driver':'raw','node-name':UAS_MULTI_DISK,
                        'file':{'driver':'file','filename':multi_image}})
        sys.stderr.write(
            f"qemu-uas-hotplug: blockdev-add multi={json.dumps(result)}\n")
        result=command(stream,'device_add',
                       {'driver':'scsi-hd','id':UAS_MULTI_DISK,
                        'bus':f'{UAS_DEVICE}.0','drive':UAS_MULTI_DISK,
                        'lun':1,'serial':UAS_MULTI_SERIAL})
        sys.stderr.write(
            f"qemu-uas-hotplug: device_add multi={json.dumps(result)}\n")
        inspect(stream,'after-usb-add',deadline_after(QMP_TIMEOUT*2))
        inspect(stream,'after-scsi-add',deadline_after(QMP_TIMEOUT*2))
        wait_for_log(log,('UAS hotremove inserted',),deadline_after(30))
    finally:
        connection.close()


if __name__=='__main__':
    main()
