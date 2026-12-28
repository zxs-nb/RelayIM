"""M07 双节点真实测试。Redis 只使用本次子进程的私有套接字。"""
from contextlib import closing, contextmanager, ExitStack
import os
from pathlib import Path
import re
import secrets
import select
import socket
import subprocess
import sys
import tempfile
import termios
import time
import uuid

sys.path.insert(0, str(Path("tests/sync").resolve()))
from reverse import call, page, register, require, wire
from integration import Terminal

CHANNEL = "relay.v1.changed"
BURST = 128


def wait_for(predicate):
    end = time.monotonic() + 8
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.05)
    raise RuntimeError("Redis readiness timeout")


class Redis:
    def __init__(self, directory):
        self.path = str(Path(directory).resolve() / "redis.sock")
        self.proc = None

    def command(self, *args):
        require(self.proc.poll() is None, "Redis stopped")
        return subprocess.check_output(["redis-cli", "-s", self.path, "--raw", *args],
                                       timeout=3, text=True).strip()

    def ready(self):
        wait_for(lambda: self.command("PUBSUB", "NUMSUB", CHANNEL) == CHANNEL + "\n2")

    def start(self):
        self.proc = subprocess.Popen(["redis-server", "--port", "0", "--unixsocket", self.path,
                                      "--unixsocketperm", "700", "--dir", str(Path(self.path).parent),
                                      "--save", "", "--appendonly", "no"], stdout=subprocess.DEVNULL)
        wait_for(lambda: Path(self.path).is_socket() and self.command("PING") == "PONG")

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            require(self.proc.wait(timeout=5) == 0, "Redis exit")


@contextmanager
def node(binary, name, path, case):
    proc = subprocess.Popen([binary, "--auth", "1", "--port", "0", "--threads", "4",
                             "--node", name, "--redis-socket", path],
                            stdout=subprocess.PIPE, text=True)
    try:
        match = re.fullmatch(r"listening=127\.0\.0\.1:(\d+) threads=4\n", proc.stdout.readline())
        require(match, "node startup")
        yield int(match[1])
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            log = proc.communicate(timeout=8)[0]
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        print(name, log.strip(), flush=True)
    require(proc.returncode == 0 and "active=0 bytes=0" in log, "node drain")
    counters = dict(re.findall(r"(\w+)=(\d+)", log))
    require(int(counters["subscriptions"]) >= 1 and int(counters["received"]) >= 1,
            "receive loop inactive")
    if case in ("B", "C"):
        require(int(counters["subscriptions"]) >= 2, "no resubscription")
    if case == "C":
        require(int(counters["received"]) == BURST + 3 and int(counters["invalid"]) == 4,
                "lost or misclassified push")
    if case in ("fragment", "mixed"):
        require(counters["received"] == "2" and counters["invalid"] == "0"
                and int(counters["sub_errors"]) == int(case == "mixed"), "push counters")
    if case == "B" and name == "A":
        require(int(counters["publish_failures"]) > 0, "failure not observed")


def login(port, name, creds, period=None):
    extra = ["--node", name]
    if period:
        extra += ["--sync-seconds", str(period)]
    secret = creds["password"].encode()
    cli = Terminal(str(port), None, [secret], creds["name"], extra=extra)
    try:
        cli.read()
        cli.command("login " + creds["name"], ("node=" + name).encode(), secret)
        cli.command("status", b"received=0 after=0")
        return cli
    except BaseException:
        cli.close()
        raise


def send(cli, target):
    body = secrets.token_hex(8).encode()
    cli.inputs.append(body)
    os.write(cli.master, f"dm {target}\n".encode())
    cli.read(b"Text: ")
    require(not termios.tcgetattr(cli.master)[3] & termios.ECHO, "text echo enabled")
    os.write(cli.master, body + b"\n")
    match = re.search(rb"STORED cid=[a-f0-9-]+ mid=(\d+)", cli.read())
    require(match, "no STORED")
    return match[1]


def check(cli, mids):
    history = cli.command("history", f"received={len(mids)} after={len(mids)}".encode())
    require(re.findall(rb"seq=\d+ mid=(\d+) from=", history) == mids, "duplicate or missing row")


def clients(a, b, redis, outage):
    sender, uid = register(a)
    receiver, target = register(b)
    with closing(login(a, "A", sender)) as left, closing(
            login(b, "B", receiver, None if outage else 60)) as right:
        if outage:
            redis.stop()
            start = time.monotonic()
            mids = [send(left, target) for _ in range(5)]
            result = right.read(b"next=5 more=False source=timer")
            elapsed = time.monotonic() - start
            require(elapsed < 10 and b"source=hint" not in result, "periodic recovery")
            check(right, mids)
            time.sleep(max(0, 30 - (time.monotonic() - start)))
            print(f"B offline={time.monotonic()-start:.2f}s source=timer rows=5 elapsed={elapsed:.3f}s")
            redis.start()
            redis.ready()
        else:
            mids = []
        start = time.monotonic()
        mids.append(send(left, target))
        right.read(f"next={len(mids)} more=False source=hint".encode())
        elapsed = time.monotonic() - start
        require(elapsed < 4, "slow cross-node hint")
        check(right, mids)
        print(f"A->B target={target} source=hint elapsed={elapsed:.3f}s mids={list(map(int, mids))}")
        if not outage:
            for _ in range(3):
                require(redis.command("PUBLISH", CHANNEL, target) == "2", "missing subscribers")
            reverse = send(right, uid)
            left.read(b"next=1 more=False source=hint")
            check(left, [reverse])
            check(right, mids)
            print("B->A source=hint repeated=3 copies=1")
        left.quit()
        right.quit()


def reconnect(a, b, redis):
    sender, uid = register(a)
    receiver, target = register(b)
    with wire.connect(a) as s, wire.connect(b) as r, wire.connect(b) as other:
        call(s, "LOGIN", "LOGGED_IN", **sender)
        for sock in (r, other):
            call(sock, "LOGIN", "LOGGED_IN", **receiver)
        call(s, "SEND_DM", "FORBIDDEN", to=uid, text="x", cid=str(uuid.uuid4()))
        for bad in ("0", "0" + target, target + "x", str(2**63)):
            require(redis.command("PUBLISH", CHANNEL, bad) == "2", "test publication")
        require(not select.select([s, r, other], [], [], 0.3)[0], "unexpected hint")
        # 单次事务批量推送，验证一次唤醒可能对应多条消息，并在后续断线前读完。
        commands = ["MULTI", *([f"PUBLISH {CHANNEL} {target}"] * BURST), "EXEC"]
        replies = subprocess.check_output(["redis-cli", "-s", redis.path, "--raw"],
                                          input="\n".join(commands) + "\n", text=True, timeout=4)
        require(replies.splitlines() == ["OK"] + ["QUEUED"] * BURST + ["2"] * BURST, "burst")
        for sock in (r, other):
            for i in range(BURST):
                require(select.select([sock], [], [], 3)[0], f"burst only {i}/{BURST}")
                require(wire.read_one(sock) == dict(v=1, type="CHANGED"), "lost batch hint")
            require(not page(sock, 0)["items"], "hint advanced state")
        require(redis.command("CLIENT", "KILL", "TYPE", "pubsub") == "2", "disconnect")
        redis.ready()
        for n in range(3):
            mid = call(s, "SEND_DM", "STORED", to=target, text=secrets.token_hex(8), cid=str(uuid.uuid4()))
            for sock in (r, other):
                require(wire.read_one(sock) == dict(v=1, type="CHANGED"), "missing cross-node CHANGED")
                require([row["mid"] for row in page(sock, n)["items"]] == [str(mid)], "bad PAGE")
        require(not select.select([s], [], [], 0.2)[0], "misrouted hint")
        print(f"C no polling, reconnect=2 devices=2 burst={BURST} hints=6 invalid=4")
        redis.stop()  # 在重连和待收状态下关节点。


def controlled_pushes(binary, path, case):
    # 私有 Unix 套接字只模拟 Redis，认证、节点和客户端读写均走真实链路。
    def bulk(value):
        return b"$%d\r\n%s\r\n" % (len(value), value)

    channel = bulk(CHANNEL.encode())
    hello = b"*2\r\n" + bulk(b"HELLO") + bulk(b"3")
    subscribe = b"*2\r\n" + bulk(b"SUBSCRIBE") + channel
    with socket.socket(socket.AF_UNIX) as listener, ExitStack() as peers:
        listener.bind(path)
        listener.listen(2)
        listener.settimeout(4)
        with node(binary, "B", path, case) as port:
            connections = [peers.enter_context(listener.accept()[0]) for _ in range(2)]
            for conn in connections:
                conn.settimeout(4)
                require(wire.exact(conn, len(hello)) == hello, "expected HELLO 3")
                conn.sendall(b"%0\r\n")
            ready, _, _ = select.select(connections, [], [], 4)
            require(len(ready) == 1, "expected one subscriber")
            sub = ready[0]
            require(wire.exact(sub, len(subscribe)) == subscribe, "wrong channel")
            sub.sendall(b">3\r\n" + bulk(b"subscribe") + channel + b":1\r\n")
            receiver, target = register(port)
            with wire.connect(port) as client:
                call(client, "LOGIN", "LOGGED_IN", **receiver)
                prefix = b">3\r\n" + bulk(b"message") + channel
                tail = bulk(target.encode())
                if case == "fragment":
                    # 一次写入完整第一条和第二条前三个节点，等首帧到达再补齐 uid。
                    sub.sendall(prefix + tail + prefix)
                else:
                    sub.sendall(prefix + tail + b"-ERR test\r\n" + prefix + tail)
                require(select.select([client], [], [], 1)[0], f"{case} only 0/2")
                require(wire.read_one(client) == dict(v=1, type="CHANGED"), "first hint")
                if case == "fragment":
                    sub.sendall(tail)
                require(select.select([client], [], [], 1)[0], f"{case} only 1/2")
                require(wire.read_one(client) == dict(v=1, type="CHANGED"), "second hint")
                require(not page(client, 0)["items"], "hint advanced state")
                print(f"{case} client_got=2")


if __name__ == "__main__":
    case, binary, migrate = sys.argv[1:]
    subprocess.run([migrate, "db/migrations"], timeout=20, check=True)
    with tempfile.TemporaryDirectory(dir="build") as directory:
        if case in ("fragment", "mixed"):
            controlled_pushes(binary, str(Path(directory).resolve() / "peer.sock"), case)
            sys.exit(0)
        redis = Redis(directory)
        try:
            if case != "C":
                redis.start()
            with node(binary, "A", redis.path, case) as a, node(binary, "B", redis.path, case) as b:
                if case == "C":
                    redis.start()
                redis.ready()
                if case == "C":
                    reconnect(a, b, redis)
                else:
                    clients(a, b, redis, case == "B")
        finally:
            redis.stop()
