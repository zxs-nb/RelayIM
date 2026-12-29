"""M10 固定故障回放。只控制本次子进程和已核对端口的 relayim_m10 实验容器。"""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import secrets
import signal
import subprocess
import sys
import tempfile
import time
import uuid

sys.path[:0] = [str(Path(p).resolve()) for p in ("deploy", "tests/cluster")]
from stream import ping, proxy
from cluster import Redis, call, register, require, wire
import integration
from replay import production, replay, login_node
from unknown import unknown

FRONT = 9100
PORTS = {"A": 9101, "B": 9102}
COMPOSE = ["docker", "compose", "-p", "relayim_m10", "-f", "deploy/lab.yml"]


def verify_lab():
    expected = dict(RELAYIM_DB_PORT="33340", RELAYIM_LAB_DIR="m10-lab",
                    RELAYIM_DB_PASSWORD_FILE=str(Path("build/m10-lab/db-password").absolute()))
    require(all(os.environ.get(key) == value for key, value in expected.items()), "M10 environment")
    address = subprocess.check_output(COMPOSE + ["port", "mysql", "3306"], timeout=10, text=True)
    require(address.strip() == "127.0.0.1:33340", "unexpected lab port")


class Node:
    def __init__(self, binary, name, redis, *, drain=2000, cid="", phase="", db_port="33340"):
        self.name = name
        self.port = PORTS[name]
        self.crashed = False
        self.log = None
        args = [binary, "--port", str(self.port), "--auth", "1", "--node", name,
                "--redis-socket", redis.path, "--drain-ms", str(drain)]
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, text=True,
                                     env=dict(os.environ, RELAYIM_DB_PORT=db_port,
                                              RELAYIM_TEST_CID=cid, RELAYIM_TEST_PHASE=phase))
        try:
            require(self.proc.stdout.readline() == f"listening=127.0.0.1:{self.port} threads=4\n",
                    f"startup {name}")
            ping(self.port)
            print(f"node={name} pid={self.proc.pid} PONG", flush=True)
        except BaseException:
            self.proc.kill()
            self.proc.wait()
            raise

    def crash(self):
        self.proc.kill()
        require(self.proc.wait(timeout=5) == -signal.SIGKILL, "wrong crash exit")
        self.crashed = True

    def finish(self):
        if self.log is not None:
            return
        try:
            self.log = self.proc.communicate(timeout=10)[0]
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
            raise
        print(self.name, self.log.strip())
        require(self.proc.returncode == 0 and "active=0 bytes=0" in self.log, "incomplete drain")

    def close(self):
        if not self.crashed and self.log is None:
            if self.proc.poll() is None:
                self.proc.terminate()
            self.finish()


class Lab:
    front = FRONT

    def __init__(self, build, redis, stack):
        self.build, self.redis, self.stack = build, redis, stack

    def start(self, name, *, test=False, **options):
        binary = self.build / ("dm_test_server" if test else "relay-server")
        node = Node(binary, name, self.redis, **options)
        self.stack.callback(node.close)
        return node


def database_offline(lab):
    a = lab.start("A")
    lab.start("B")
    lab.redis.ready()
    sender, uid = register(a.port)
    _, target = register(a.port)
    msg = dict(to=target, cid=str(uuid.uuid4()), text=secrets.token_hex(8))
    integration.observe(uid, target, msg["cid"], 0, 0)
    with proxy(), wire.connect(FRONT) as peer:
        require(login_node(peer, sender, uid) == "A", "expected A")
        peer.settimeout(8)
        verify_lab()
        try:
            subprocess.run(COMPOSE + ["stop", "mysql"], timeout=30, check=True)
            running = subprocess.check_output(COMPOSE + ["ps", "--status", "running", "-q", "mysql"],
                                              timeout=10)
            require(not running.strip(), "lab MySQL still running")
            for _ in range(2):
                rid = uuid.uuid4().hex
                peer.sendall(wire.encode(dict(v=1, rid=rid, type="SEND_DM", **msg)))
                ping(FRONT)
                reply = wire.read_one(peer)
                require(reply.get("code") in ("BUSY", "TEMPORARY", "UNKNOWN") and reply == dict(
                    v=1, rid=rid, type="ERROR", code=reply["code"], retryable=True), "false ACK")
                print("MySQL=off PONG retryable", reply["code"])
        finally:
            subprocess.run(COMPOSE + ["start", "--wait", "--wait-timeout", "40", "mysql"],
                           check=True, timeout=50)
            verify_lab()
        integration.observe(uid, target, msg["cid"], 0, 0)
        mid = call(peer, "SEND_DM", "STORED", **msg)
        require(integration.observe(uid, target, msg["cid"], 1, 1) == mid, "restart failed")
        print(f"MySQL=restored cid={msg['cid']} mid={mid} copies=1")


def wait_closed(port):
    until = time.monotonic() + 2
    while time.monotonic() < until:
        try:
            with wire.connect(port):
                pass
        except ConnectionResetError:
            continue
        except ConnectionRefusedError:
            return
        time.sleep(0.01)
    raise RuntimeError("listener still open")


def expect_eof(peer):
    try:
        require(peer.recv(1) == b"", "unexpected reply during shutdown")
    except ConnectionResetError:
        pass


def drain_test(build, redis, expire):
    with ExitStack() as stack:
        node = Node(build / "relay-server", "A", redis, drain=150 if expire else 2000)
        stack.callback(node.close)
        creds, sender = register(node.port)
        _, target = register(node.port)
        peer = stack.enter_context(wire.connect(node.port))
        call(peer, "LOGIN", "LOGGED_IN", **creds)
        msg = dict(cid=str(uuid.uuid4()), to=target, text=secrets.token_hex(8))
        integration.observe(sender, target, msg["cid"], 0, 0)
        with subprocess.Popen([build / "fault_lock", target], text=True, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as lock:
            require(lock.stdout.readline() == "locked\n", "missing lock")
            peer.sendall(wire.encode(dict(v=1, type="SEND_DM", rid="inflight", **msg)) +
                         wire.encode(dict(v=1, type="PING", rid="late")))
            require(lock.stdout.readline() == "waiting\n", "missing blocked send")
            node.proc.terminate()
            wait_closed(node.port)
            if expire:
                expect_eof(peer)
            lock.communicate("release\n", timeout=5)
            require(lock.returncode == 0, "lock release")
        if not expire:
            reply = wire.read_one(peer)
            require(reply == dict(v=1, type="STORED", rid="inflight", cid=msg["cid"], mid=reply.get("mid")),
                    "lost in-flight response")
            expect_eof(peer)
        node.finish()
        mid = integration.observe(sender, target, msg["cid"], 1, 1)
        if expire:
            require("timeouts=1 " in node.log and msg["cid"] in node.log, "missing unresolved key")
        else:
            require("timeouts=0 " in node.log and reply["mid"] == str(mid), "drain mid")
        print(f"drain expired={expire} SQL mid={mid} copies=1")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path("build/debug"))
    parser.add_argument("--case", required=True, choices=("drain", "database-offline", "production",
                                                          "before-commit", "committed-before-reply", "unknown"))
    args = parser.parse_args()
    build = args.build
    verify_lab()
    integration.observer = build / "dm_observe"
    subprocess.run([build / "db_migrate", "db/migrations"], check=True, timeout=20)
    subprocess.run([build / "fault_lock"], check=True, timeout=10)
    with tempfile.TemporaryDirectory(dir="build") as directory, ExitStack() as stack:
        redis = Redis(directory)
        stack.callback(redis.stop)
        redis.start()
        lab = Lab(build, redis, stack)
        if args.case == "drain":
            for expire in (False, True):
                drain_test(build, redis, expire)
        elif args.case == "database-offline":
            database_offline(lab)
        elif args.case == "production":
            production(lab)
        elif args.case == "unknown":
            unknown(lab)
        else:
            replay(lab, "before" if args.case == "before-commit" else "after")


if __name__ == "__main__":
    main()
