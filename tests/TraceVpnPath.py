import argparse
import shutil
import socket
import socketserver
import subprocess
import tempfile
import threading
import time
from pathlib import Path


def receive(sock, count):
    data = bytearray()
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise EOFError
        data.extend(chunk)
    return bytes(data)


def socks_address(sock, address_type):
    if address_type == 1:
        return receive(sock, 6)
    if address_type == 4:
        return receive(sock, 18)
    if address_type == 3:
        length = receive(sock, 1)
        return length + receive(sock, length[0] + 2)
    raise ValueError("unknown SOCKS address type")


def socks_connect(client, upstream, report):
    request = receive(client, 2)
    if request[0] != 5:
        raise ValueError("expected SOCKS5")
    upstream.sendall(request + receive(client, request[1]))
    method = receive(upstream, 2)
    client.sendall(method)

    if method[1] == 2:
        header = receive(client, 2)
        password_length = receive(client, header[1] + 1)
        upstream.sendall(header + password_length + receive(client, password_length[-1]))
        result = receive(upstream, 2)
        client.sendall(result)
        if result[1] != 0:
            report("SOCKS authentication rejected")
            return False
    elif method[1] != 0:
        report("SOCKS method rejected")
        return False

    request = receive(client, 4)
    if request[1] != 1:
        raise ValueError("expected TCP CONNECT")
    upstream.sendall(request + socks_address(client, request[3]))
    report("SOCKS CONNECT sent")
    reply = receive(upstream, 4)
    client.sendall(reply + socks_address(upstream, reply[3]))
    report(f"SOCKS CONNECT status {reply[1]}")
    return reply[1] == 0


def watch_record(buffer, chunk, direction, report):
    buffer.extend(chunk[:6 - len(buffer)])
    if len(buffer) < 6:
        return True
    kind, major = buffer[:2]
    size = int.from_bytes(buffer[3:5], "big")
    if major != 3 or kind not in (20, 21, 22, 23) or size > 18432:
        report(f"{direction}: no TLS record header")
    elif kind == 22 and buffer[5] in (1, 2):
        label = "ClientHello" if buffer[5] == 1 else "ServerHello"
        report(f"{direction}: {label}, TLS record {size} bytes")
    else:
        report(f"{direction}: TLS record type {kind}, {size} bytes")
    return False


class Tap(socketserver.StreamRequestHandler):
    def handle(self):
        self.request.settimeout(21)
        started = time.monotonic()

        with self.server.sequence_lock:
            self.server.sequence += 1
            attempt = self.server.sequence

        def report(message):
            elapsed = round((time.monotonic() - started) * 1000)
            print(f"flow {attempt} +{elapsed} ms {message}", flush=True)

        def send(source, target, direction):
            prefix = bytearray()
            observe = True
            try:
                while block := source.recv(16384):
                    if observe:
                        observe = watch_record(prefix, block, direction, report)
                    target.sendall(block)
            except TimeoutError:
                report(f"{direction}: timeout")
            except OSError:
                report(f"{direction}: reset")
            finally:
                try:
                    target.shutdown(socket.SHUT_WR)
                except OSError:
                    pass

        try:
            with socket.create_connection(("127.0.0.1", self.server.egress_port), timeout=3) as upstream:
                upstream.settimeout(21)
                if not socks_connect(self.request, upstream, report):
                    return
                send_up = threading.Thread(target=send, args=(self.request, upstream, "outbound"), daemon=True)
                send_up.start()
                send(upstream, self.request, "inbound")
                send_up.join()
        except (EOFError, OSError, ValueError):
            report("closed before CONNECT completed")


def trace(tester, state, entry, relay):
    with tempfile.TemporaryDirectory(prefix="vpn-path-", dir=tester.parent) as folder:
        lab = Path(folder)
        exe = lab / tester.name
        shutil.copy2(tester, exe)
        shutil.copytree(tester.parent / "core", lab / "core")

        with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Tap) as monitor:
            monitor.sequence_lock = threading.Lock()
            monitor.sequence = 0
            command = [exe, "--path-check", state, entry, str(monitor.server_address[1])]
            if relay:
                command.append(relay)
            with subprocess.Popen(command, cwd=lab, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, encoding="utf-8", errors="replace") as process:
                try:
                    for line in process.stdout:
                        if line.startswith("trace-egress-port "):
                            monitor.egress_port = int(line.split()[-1])
                            break
                        print(line.rstrip(), flush=True)
                    else:
                        return process.wait()

                    worker = threading.Thread(target=monitor.serve_forever, daemon=True)
                    worker.start()
                    try:
                        for line in process.stdout:
                            print(line.rstrip(), flush=True)
                        return process.wait()
                    finally:
                        monitor.shutdown()
                        worker.join()
                finally:
                    if process.poll() is None:
                        process.terminate()
                        process.wait()


def main():
    parser = argparse.ArgumentParser(description="Trace SOCKS CONNECT and TLS records for one saved VPN profile.")
    parser.add_argument("tester", type=Path)
    parser.add_argument("state", type=Path)
    parser.add_argument("profile")
    parser.add_argument("--relay")
    args = parser.parse_args()
    return trace(args.tester.resolve(strict=True), args.state.resolve(strict=True), args.profile, args.relay)


if __name__ == "__main__":
    raise SystemExit(main())
