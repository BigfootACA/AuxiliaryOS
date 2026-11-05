#!/usr/bin/env python3
"""Local TCP/UDP echo service for the QEMU user-network regression."""

import argparse
import errno
import queue
import signal
import socket
import sys
import threading
import time


PEER_DISCONNECT_ERRNOS = {
    errno.ECONNABORTED,
    errno.ECONNRESET,
    errno.ENOTCONN,
    errno.EPIPE,
}
TCP_IDLE_TIMEOUT = 5.0


def peer_disconnected(error: OSError) -> bool:
    return error.errno in PEER_DISCONNECT_ERRNOS


def udp_worker(server: socket.socket, stopping: threading.Event) -> None:
    with server:
        server.settimeout(0.2)
        while not stopping.is_set():
            try:
                data, peer = server.recvfrom(65535)
            except socket.timeout:
                continue
            except OSError as error:
                if stopping.is_set():
                    break
                raise error
            try:
                server.sendto(data, peer)
            except OSError as error:
                if stopping.is_set():
                    break
                if not peer_disconnected(error):
                    raise error


def tcp_worker(server: socket.socket, stopping: threading.Event) -> None:
    with server:
        server.settimeout(0.2)
        while not stopping.is_set():
            try:
                connection, _ = server.accept()
            except socket.timeout:
                continue
            except OSError as error:
                if stopping.is_set():
                    break
                raise error
            with connection:
                connection.settimeout(0.2)
                idle_deadline = time.monotonic() + TCP_IDLE_TIMEOUT
                while not stopping.is_set():
                    try:
                        data = connection.recv(65536)
                    except socket.timeout:
                        if time.monotonic() >= idle_deadline:
                            break
                        continue
                    except OSError as error:
                        if stopping.is_set() or peer_disconnected(error):
                            break
                        raise error
                    if not data:
                        break
                    idle_deadline = time.monotonic() + TCP_IDLE_TIMEOUT
                    try:
                        connection.sendall(data)
                    except socket.timeout:
                        break
                    except OSError as error:
                        if stopping.is_set() or peer_disconnected(error):
                            break
                        raise error


def run_worker(name, worker, server, stopping, failures) -> None:
    try:
        worker(server, stopping)
    except Exception as error:  # Keep the main thread responsible for exit status.
        failures.put((name, error))
        stopping.set()


def port_number(value: str) -> int:
    try:
        port = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("must be an integer") from error
    if not 0 <= port <= 65535:
        raise argparse.ArgumentTypeError("must be in the range 0..65535")
    return port


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tcp-port", type=port_number, default=0)
    parser.add_argument("--udp-port", type=port_number, default=0)
    args = parser.parse_args()
    stopping = threading.Event()
    signal.signal(signal.SIGINT, lambda _signum, _frame: stopping.set())
    signal.signal(signal.SIGTERM, lambda _signum, _frame: stopping.set())
    tcp_server = None
    udp_server = None
    try:
        tcp_server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        udp_server = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        tcp_server.bind(("127.0.0.1", args.tcp_port))
        udp_server.bind(("127.0.0.1", args.udp_port))
        tcp_server.listen(16)
    except OSError as error:
        if tcp_server is not None:
            tcp_server.close()
        if udp_server is not None:
            udp_server.close()
        print(f"network echo server: cannot bind listening sockets: {error}",
              file=sys.stderr, flush=True)
        return 1

    failures = queue.Queue()
    threads = [
        threading.Thread(
            name="tcp-echo",
            target=run_worker,
            args=("TCP", tcp_worker, tcp_server, stopping, failures),
        ),
        threading.Thread(
            name="udp-echo",
            target=run_worker,
            args=("UDP", udp_worker, udp_server, stopping, failures),
        ),
    ]
    for thread in threads:
        thread.start()
    print(f"network echo server ports {tcp_server.getsockname()[1]} "
          f"{udp_server.getsockname()[1]}", flush=True)
    print("network echo server ready", flush=True)
    for thread in threads:
        thread.join()
    failed = False
    while not failures.empty():
        name, error = failures.get()
        print(f"network echo server: {name} worker failed: {error}",
              file=sys.stderr, flush=True)
        failed = True
    if failed:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
