"""经同一个 TCP 入口复现 F01、F02、F06。客户端和 SQLite 使用正式 CLI 实现。"""
from contextlib import closing
import os
from pathlib import Path
import re
import secrets
import signal
import time
import uuid

from cluster import call, check, login, register, send, wire, require
from integration import observe, outbox
from stream import proxy


def stopped(proc):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        info = os.waitid(os.P_PID, proc.pid, os.WSTOPPED | os.WNOHANG)
        if info:
            require(info.si_code == os.CLD_STOPPED and info.si_status == signal.SIGSTOP, "wrong stop")
            return
        require(proc.poll() is None, "early exit")
        time.sleep(0.01)
    raise RuntimeError("missing commit barrier")


def login_node(sock, creds, uid):
    rid = uuid.uuid4().hex
    sock.sendall(wire.encode(dict(v=1, rid=rid, type="LOGIN", **creds)))
    reply = wire.read_one(sock)
    require(reply.get("node") in ("A", "B") and reply == dict(
        v=1, rid=rid, type="LOGGED_IN", uid=uid, node=reply["node"]), "wrong login")
    return reply["node"]


def fresh_send(port, creds, uid, target, right):
    # 被动摘除到期后，必须实际登录 A，才能将乙的提示记作跨节点恢复。
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        with wire.connect(port) as peer:
            if login_node(peer, creds, uid) == "A":
                right.command("sync 20", b"source=manual")
                cid = str(uuid.uuid4())
                mid = call(peer, "SEND_DM", "STORED", to=target, cid=cid, text=secrets.token_hex(8))
                right.read(b"next=3 more=False source=hint")
                require(observe(uid, target, cid, 3, 3) == mid, "new key mismatch")
                return mid
        time.sleep(0.1)
    raise RuntimeError("no new connection reached restored A")


def replay(lab, phase):
    port = lab.front
    b = lab.start("B")
    sender, uid = register(b.port)
    receiver, target = register(b.port)
    profile = sender["name"]
    with closing(outbox.open_db(Path("build/cli") / (profile + ".sqlite3"))) as db:
        cid = outbox.enqueue(db, f"{profile}:{uid}", target, secrets.token_hex(12))
    observe(uid, target, cid, 0, 0)
    print(f"initial uid={uid} target={target} cid={cid} rows=0 head=0 profiles={profile},{receiver['name']}")
    a = lab.start("A", test=True, cid=cid, phase=phase)
    lab.redis.ready()
    with proxy(), closing(login(port, "A", sender)) as left, closing(login(port, "B", receiver, 4)) as right:
        first = send(left, target)
        right.read(b"next=1 more=False source=hint")
        check(right, [first])
        print(f"warm A->B mid={int(first)} source=hint after=1")
        lab.redis.stop()
        require(not Path(lab.redis.path).exists(), "Redis still listening")
        start = time.monotonic()
        os.write(left.master, f"retry {cid}\n".encode())
        stopped(a.proc)
        print(f"barrier={phase} node=A pid={a.proc.pid} SIGSTOP Redis=off", flush=True)
        a.crash()
        require(b"STORED" not in left.read("请重新连接".encode()) and left.process.wait(timeout=5) == 1,
                "unexpected first ACK")
        committed = phase == "after"
        old = observe(uid, target, cid, 1 + committed, 2 if committed else 0)
        print(f"before retry SQL mid={old} rows={int(committed)} copies={int(committed)} head={1+committed}")
        if committed:
            result = right.read(b"next=2 more=False source=timer")
            require(b"source=hint" not in result, "unexpected hint during outage")
            check(right, [first, str(old).encode()])
            elapsed = time.monotonic() - start
            print(f"Redis=off source=timer after=2 elapsed={elapsed:.3f}s")
            require(elapsed < 10, "late periodic recovery")
        with closing(login(port, "B", sender)) as retry:
            require(cid.encode() in retry.command("pending", b"pending=1"), "lost pending")
            reply = retry.command("retry " + cid, b"STORED")
            match = re.search(rb"STORED cid=([a-f0-9-]+) mid=(\d+)", reply)
            require(match and match[1] == cid.encode(), "wrong retry key")
            mid = int(match[2])
            retry.command("pending", b"pending=0")
            retry.quit()
        require(mid == observe(uid, target, cid, 2, 2) and (not committed or mid == old), "retry mismatch")
        if not committed:
            right.read(b"next=2 more=False source=hint")
        check(right, [first, match[2]])
        print(f"retry node=B mid={mid} copies=1 pending=0 received=2 after=2")
        lab.redis.start()
        lab.start("A")
        lab.redis.ready()
        final = fresh_send(port, sender, uid, target, right)
        check(right, [first, match[2], str(final).encode()])
        require(observe(uid, target, cid, 3, 2) == mid, "replay changed")
        right.quit()
        print(f"restored subscribers=2 A->B mid={final} source=hint received=3 after=3")
    b.close()
    require(int(re.search(r"subscriptions=(\d+)", b.log)[1]) >= 2, "missing B resubscription")


def production(lab):
    binary = (lab.build / "relay-server").read_bytes()
    require(all(key not in binary for key in (b"RELAYIM_TEST_CID", b"RELAYIM_TEST_PHASE")),
            "test hook in normal server")
    cid = str(uuid.uuid4())
    a = lab.start("A", cid=cid, phase="after")
    b = lab.start("B")
    lab.redis.ready()
    sender, uid = register(a.port)
    receiver, target = register(b.port)
    observe(uid, target, cid, 0, 0)
    with proxy(), wire.connect(lab.front) as left, closing(login(lab.front, "B", receiver)) as right:
        require(login_node(left, sender, uid) == "A", "expected A")
        b.close()
        right.read("请重新连接".encode())
        require(right.process.wait(timeout=5) == 1, "old B client still alive")
        mids = []
        for key in (cid, str(uuid.uuid4()), str(uuid.uuid4())):
            mid = call(left, "SEND_DM", "STORED", to=target, cid=key, text=secrets.token_hex(8))
            mids.append(str(mid).encode())
            require(observe(uid, target, key, len(mids), len(mids)) == mid, "SQL mismatch")
        # 沿用原 profile，重登的首次 SYNC 会在登录命令返回前完成。
        with closing(integration_login(lab.front, receiver, target)) as again:
            check(again, mids)
            again.quit()
        print(f"production hooks=absent B->A received=3 after=3 mids={list(map(int, mids))}")


def integration_login(port, creds, uid):
    from integration import login_cli
    cli = login_cli(port, creds, uid, creds["name"], [creds["password"].encode()])
    try:
        cli.command("status", b"node=A")
        return cli
    except BaseException:
        cli.close()
        raise
