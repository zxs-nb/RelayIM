"""启动本次构建的节点，只访问其分配到的 IPv4 回环端口。"""
import concurrent.futures
import contextlib
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import wire

SERVER = sys.argv.pop(1)


def ping(rid):
    return wire.encode(dict(v=1, type="PING", rid=rid))


def closed(sock):
    try:
        return sock.recv(1) == b""
    except ConnectionResetError:
        return True


class TcpTests(unittest.TestCase):
    @contextlib.contextmanager
    def node(self, threads=4, *args):
        with subprocess.Popen([SERVER, "--port", "0", "--threads", str(threads), *args],
                              stdout=subprocess.PIPE, text=True) as proc:
            try:
                ready = proc.stdout.readline().strip()
                self.assertRegex(ready, rf"^listening=127\.0\.0\.1:[0-9]+ threads={threads}$")
                port = int(ready.split()[0].split(":")[1])
                yield port
            finally:
                proc.terminate()
                try:
                    self.summary, _ = proc.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
            self.assertEqual(proc.returncode, 0)
            self.assertIn("active=0 bytes=0", self.summary)

    def test_wire_and_errors(self):
        with self.node(1) as port:
            wire.probe(port)
            with wire.connect(port) as sock:
                sock.sendall(wire.encode(dict(v=1, type="PING", rid="x", uid=1)) +
                             ping("ok") + wire.encode(dict(v=2, type="PING", rid="y")) +
                             ping("ignored"))
                self.assertEqual(wire.read_one(sock), dict(v=1, type="ERROR", rid="x",
                                 code="BAD_REQUEST", retryable=False))
                self.assertEqual(wire.read_one(sock), dict(v=1, type="PONG", rid="ok"))
                self.assertEqual(wire.read_one(sock), dict(v=1, type="ERROR", rid="y",
                                 code="UNSUPPORTED_VERSION", retryable=False))
                self.assertTrue(closed(sock))
            for body in (b'{"rid":"x","rid":"y"}', b'{"rid":"!"}', b'[]', b'\xff'):
                with wire.connect(port) as sock:
                    sock.sendall(struct.pack("!I", len(body)) + body + ping("ignored"))
                    self.assertTrue(closed(sock))

    def test_first_byte_and_body_deadline(self):
        with self.node(2, "--frame-ms", "300", "--idle-ms", "2000") as port:
            for part in (b"\x00", ping("partial")[:-1]):
                with wire.connect(port) as sock:
                    start = time.monotonic()
                    sock.sendall(part)
                    self.assertTrue(closed(sock))
                    self.assertTrue(.20 <= time.monotonic() - start < 1.5)
        self.assertIn("closed=2 timeouts=2 ", self.summary)

    def test_idle_and_rearm(self):
        with self.node(4, "--frame-ms", "200", "--idle-ms", "700") as port:
            with wire.connect(port) as sock:
                for rid in ("first", "second", "third"):
                    sock.sendall(ping(rid))
                    self.assertEqual(wire.read_one(sock)["rid"], rid)
                    time.sleep(.30)
                self.assertTrue(closed(sock))
        self.assertIn("closed=1 timeouts=1 ", self.summary)

    def test_parallel_half_close_and_stop(self):
        def client(i):
            with wire.connect(port) as sock:
                ids = [f"p{i}_{j}" for j in range(40)]
                sock.sendall(b"".join(map(ping, ids)) + ping("tail")[:-1])
                sock.shutdown(socket.SHUT_WR)
                for rid in ids:
                    self.assertEqual(wire.read_one(sock), dict(v=1, type="PONG", rid=rid))
                self.assertTrue(closed(sock))

        with contextlib.ExitStack() as peers:
            with self.node() as port:
                with concurrent.futures.ThreadPoolExecutor(8) as pool:
                    list(pool.map(client, range(24)))
                for _ in range(8):
                    sock = peers.enter_context(wire.connect(port))
                    sock.sendall(ping("live") + b"\x00")
                    self.assertEqual(wire.read_one(sock)["rid"], "live")
            self.assertIn("closed=32 timeouts=0 ", self.summary)

    def test_response_budget_includes_header(self):
        size = len(wire.encode(dict(v=1, type="PONG", rid="exact")))
        for option in ("--session-bytes", "--node-bytes"):
            with self.node(4, option, str(size)) as port:
                with wire.connect(port) as sock:
                    sock.sendall(ping("exact"))
                    self.assertEqual(wire.read_one(sock)["rid"], "exact")
                    sock.sendall(ping("longer"))
                    self.assertTrue(closed(sock))
                with wire.connect(port) as other:
                    other.sendall(ping("ok"))
                    self.assertEqual(wire.read_one(other)["rid"], "ok")
            self.assertIn("overloads=1 ", self.summary)

    def test_frame_deadline_does_not_restart_at_body(self):
        with self.node(4, "--frame-ms", "800") as port:
            with wire.connect(port) as sock:
                frame = ping("slow")
                sock.sendall(frame[:1])
                time.sleep(.50)
                sock.sendall(frame[1:-1])
                # 距离原截止时间约 300 ms。若读体重新计时则会等满 800 ms。
                sock.settimeout(.65)
                self.assertTrue(closed(sock))
        self.assertIn("closed=1 timeouts=1 ", self.summary)

    def test_admission(self):
        for option in ("--max-connections", "--accept-per-sec"):
            with self.node(4, option, "1") as port:
                with wire.connect(port) as first:
                    first.sendall(ping("a"))
                    self.assertEqual(wire.read_one(first)["rid"], "a")
                    with wire.connect(port) as second:
                        self.assertTrue(closed(second))
                    first.sendall(ping("b"))
                    self.assertEqual(wire.read_one(first)["rid"], "b")
            self.assertIn("rejected=1 ", self.summary)


if __name__ == "__main__":
    unittest.main(verbosity=2)
