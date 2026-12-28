"""真实回环节点、CLI 和 MySQL。仅测试节点支持按键暂停，父进程等到 SIGSTOP 才注入退出。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, contextmanager, ExitStack
import os
from pathlib import Path
import re
import secrets
import signal
import subprocess
import sys
import termios
import threading
import time
import uuid

sys.path.insert(0, str(Path("tests/auth").resolve()))
from cli_test import Terminal, read_uid, require
from conflict import probe
import outbox
import wire


@contextmanager
def node(binary, **env):
    proc = subprocess.Popen([binary, "--auth", "1", "--port", "0", "--threads", "4"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=dict(os.environ, **env))
    try:
        line = proc.stdout.readline()
        match = re.fullmatch(rb"listening=127\.0\.0\.1:([0-9]+) threads=4\n", line)
        require(match, "server startup")
        yield proc, int(match[1])
    finally:
        if proc.poll() is None:
            if env:
                proc.kill()
            else:
                proc.terminate()
        try:
            log = proc.communicate(timeout=12)[0]
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
    if env:
        require(proc.returncode == -signal.SIGKILL and not log, "expected controlled crash")
    else:
        require(proc.returncode == 0 and re.fullmatch(
            rb"closed=\d+ timeouts=0 rejected=0 overloads=0 logins=\d+ active=0 bytes=0\n", log),
            "unexpected output or incomplete drain")


def call(sock, kind, expected, **fields):
    rid = secrets.token_hex(8)
    sock.sendall(wire.encode(dict(v=1, type=kind, rid=rid, **fields)))
    reply = wire.read_one(sock)
    require(reply["rid"] == rid and reply["v"] == 1, "envelope")
    if expected in ("REGISTERED", "LOGGED_IN"):
        require(reply["type"] == expected and outbox.valid_id(reply["uid"]), "auth")
        return reply["uid"]
    if expected == "race" and reply["type"] == "ERROR":
        expected = "IDEMPOTENCY_CONFLICT"
    if expected in ("STORED", "race"):
        require(outbox.valid_id(reply.get("mid")) and reply == dict(
            v=1, type="STORED", rid=rid, cid=fields["cid"], mid=reply["mid"]), "STORED")
        return int(reply["mid"])
    require(reply == dict(v=1, type="ERROR", rid=rid, code=expected, retryable=False), expected)


def register(port):
    creds = dict(name="m05_" + secrets.token_hex(6), password=secrets.token_hex(16))
    with wire.connect(port) as client:
        return creds, call(client, "REGISTER", "REGISTERED", **creds)


def observe(sender, target, cid, total, seq):
    data = subprocess.check_output([observer, sender, target, cid], timeout=10)
    count, mid, copies, correct, index, head, rows, low, high = map(int, data.split())
    n = int(seq != 0)
    require((count, copies, correct, index) == (n, n, n, seq) and (mid > 0) == bool(n), "message or copies")
    require((head, rows, low, high) == (total, total, int(total > 0), total), "seq gap")
    return mid


def race(port):
    sender, uid = register(port)
    another, uid2 = register(port)
    _, target = register(port)
    key = str(uuid.uuid4())
    body = secrets.token_hex(10) + chr(0) + "界" + " " * 4072
    msg = dict(cid=key, to=target, text=body)
    observe(uid, target, key, 0, 0)
    with ExitStack() as stack:
        sockets = [stack.enter_context(wire.connect(port)) for _ in range(20)]
        client = sockets[0]
        call(client, "SEND_DM", "AUTH_REQUIRED", **msg)
        for sock in sockets:
            sock.settimeout(15)
            require(call(sock, "LOGIN", "LOGGED_IN", **sender) == uid, "different sender")
        call(client, "SEND_DM", "BAD_REQUEST", sender_id=uid2, **msg)
        call(client, "SEND_DM", "FORBIDDEN", **dict(msg, to=uid))
        call(client, "SEND_DM", "NOT_FOUND", **dict(msg, to=str(2**63-1)))

        def simultaneous(commands, expected="STORED"):
            gate = threading.Barrier(20, timeout=10)

            def submit(sock, command):
                gate.wait()
                return call(sock, "SEND_DM", expected, **command)

            with ThreadPoolExecutor(20) as pool:
                return list(pool.map(submit, sockets, commands))

        mids = simultaneous([msg] * 20)
        require(len(set(mids)) == 1 and mids[0] == observe(uid, target, key, 1, 1), "race mid")
        for change in (dict(to=uid2), dict(to=uid), dict(to=str(2**63-1)), dict(text=body[:-1])):
            call(client, "SEND_DM", "IDEMPOTENCY_CONFLICT", **dict(msg, **change))
        require(call(client, "SEND_DM", "STORED", **msg) == mids[0], "changed original")
        with wire.connect(port) as other:
            call(other, "LOGIN", "LOGGED_IN", **another)
            mid2 = call(other, "SEND_DM", "STORED", **msg)
            require(mid2 != mids[0] and mid2 == observe(uid2, target, key, 2, 2), "sender scope")
        new = simultaneous([dict(msg, cid=str(uuid.uuid4())) for _ in sockets])
        require(len(set(new)) == 20 and observe(uid, target, key, 22, 1) == mids[0], "hot recipient")
        disputed = str(uuid.uuid4())
        variants = [dict(msg, cid=disputed, text=body), dict(msg, cid=disputed, text=body[:-1])]
        results = simultaneous(variants * 10, "race")
        winner = observe(uid, target, disputed, 23, 23)
        require(results == [winner, None] * 10 or results == [None, winner] * 10, "mixed payload race")
        print(f"A sender={uid} target={target} 20/20 mid={mids[0]} copies=1 scope=OK hot_seq=1..23 mixed=10+10")


def login_cli(port, creds, uid, profile, inputs):
    cli = Terminal(str(port), None, inputs, profile)
    try:
        cli.read()
        reply = cli.command("login " + creds["name"], b"LOGGED_IN", creds["password"].encode())
        require(read_uid(reply) == ("uid=" + uid).encode(), "CLI uid")
        return cli
    except BaseException:
        cli.close()
        raise


def rehearse(port):
    sender, uid = register(port)
    _, target = register(port)
    profile = sender["name"]
    body = secrets.token_hex(10).encode()
    with closing(login_cli(port, sender, uid, profile, [body, sender["password"].encode()])) as cli:
        os.write(cli.master, f"dm {target}\n".encode())
        cli.read(b"Text: ")
        require(not termios.tcgetattr(cli.master)[3] & termios.ECHO, "body echo")
        os.write(cli.master, body + b"\n")
        pattern = rb"rid=(\w+) STORED cid=([a-f0-9-]{36}) mid=([1-9][0-9]*)\r?\n"
        first = re.search(pattern, cli.read())
        require(first, "first send")
        cid = first[2].decode()
        second = re.search(pattern, cli.command("retry " + cid, b"STORED"))
        require(second and first[1] != second[1] and first.groups()[1:] == second.groups()[1:], "CLI retry")
        cli.command("pending", b"pending=0")
        cli.quit()
    with wire.connect(port) as sock:
        call(sock, "LOGIN", "LOGGED_IN", **sender)
        probe(sock, profile, f"{profile}:{uid}", cid)
        require(call(sock, "SEND_DM", "STORED", cid=cid, to=target, text=body.decode()) ==
                int(first[3]) == observe(uid, target, cid, 1, 1), "B SQL mismatch")
    print(f"B profile={profile} uid={uid} to={target} cid={cid} mid={int(first[3])} retry=OK copies=1 seq=1")


def crash(port, test_server, phase):
    sender, uid = register(port)
    _, target = register(port)
    profile = sender["name"]
    account = f"{profile}:{uid}"
    path = Path("build/cli") / (profile + ".sqlite3")
    with closing(outbox.open_db(path)) as db:
        cid = outbox.enqueue(db, account, target, secrets.token_hex(15))
    observe(uid, target, cid, 0, 0)
    inputs = [sender["password"].encode()]
    with node(test_server, RELAYIM_TEST_CID=cid, RELAYIM_TEST_PHASE=phase) as (proc, fault_port):
        with closing(login_cli(fault_port, sender, uid, profile, inputs)) as cli:
            os.write(cli.master, f"retry {cid}\n".encode())
            deadline = time.monotonic() + 10
            while True:
                child, status = os.waitpid(proc.pid, os.WNOHANG | os.WUNTRACED)
                if child:
                    require(os.WIFSTOPPED(status) and os.WSTOPSIG(status) == signal.SIGSTOP, "missing barrier")
                    break
                require(time.monotonic() < deadline, "barrier timeout")
                time.sleep(0.01)
            proc.kill()
            require(b"STORED" not in cli.read("请重新连接".encode()) and cli.process.wait(timeout=5) == 1,
                    "ack escaped barrier")
    n = int(phase == "after")
    old = observe(uid, target, cid, n, n)
    with closing(login_cli(port, sender, uid, profile, inputs)) as cli:
        require(cid.encode() in cli.command("pending", b"pending=1"), "lost pending")
        retry = cli.command("retry " + cid, b"STORED")
        mid = int(re.search(rb"mid=(\d+)\r?\n", retry)[1])
        cli.command("pending", b"pending=0")
        cli.quit()
    require(mid == observe(uid, target, cid, 1, 1) and (not old or mid == old), "recovery mismatch")
    print(f"C phase={phase} uid={uid} to={target} before_retry_mid={old} recovered={mid} copies=1 seq=1")


if __name__ == "__main__":
    server, migrate, observer, *test = sys.argv[1:]
    subprocess.run([migrate, "db/migrations"], check=True, timeout=20)
    with node(server) as (_, port):
        if test:
            for point in ("before", "after"):
                crash(port, test[0], point)
        else:
            race(port)
            rehearse(port)
