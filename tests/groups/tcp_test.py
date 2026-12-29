"""隔离库上的群聊验收。观察器只输出群成员、序号、扇出数和锁屏障。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, ExitStack
import os
import re
import secrets
import subprocess
import sys
import termios
from threading import Barrier

from demo import call, check_page, demo, group, key, login, node, register, request, require, wire
from integration import login_cli


def observe(gid, members, mid=None, targets=()):
    actual = subprocess.check_output([observer, gid], timeout=10, text=True).splitlines()
    expected = [f"member {uid} {int(uid in targets)}" for uid in sorted(members, key=int)]
    if mid:
        expected.append(f"message {mid} {members[0]} {len(targets)} {len(targets)}")
        expected.extend(f"copy {mid} {uid} 1" for uid in sorted(targets, key=int))
    require(actual == expected, f"SQL mismatch {actual} vs {expected}")


def validation(port):
    user = register(port)
    create = dict(cid=key(), name="界"*20 + "\0   ")
    msg = dict(cid=create["cid"], gid="1", text="界" + "\0"*4093)
    with wire.connect(port) as s:
        for op, fields in (("CREATE_GROUP", create), ("JOIN_GROUP", dict(gid="1")), ("SEND_GROUP", msg)):
            call(s, op, "AUTH_REQUIRED", **fields)
            for field in ("uid", "sender_id", "owner_id", "kind"):
                require(request(s, op, **fields, **{field: "1"}) ==
                        dict(type="ERROR", code="BAD_REQUEST", retryable=False), "extra field")
            for field in fields:
                call(s, op, "BAD_REQUEST", **{k: v for k, v in fields.items() if k != field})
        call(s, "LOGIN", "LOGGED_IN", **user[0])
        for value in (0, None, True, "0", "01", "-1", "1 ", str(2**63)):
            call(s, "JOIN_GROUP", "BAD_REQUEST", gid=value)
            call(s, "SEND_GROUP", "BAD_REQUEST", **dict(msg, gid=value))
        for value in (1, "", None, create["name"] + " "):
            call(s, "CREATE_GROUP", "BAD_REQUEST", **dict(create, name=value))
        for value in (None, "", 1, msg["text"] + " "):
            call(s, "SEND_GROUP", "BAD_REQUEST", **dict(msg, text=value))
        for value in (None, key()[:-1], "A" + key()[1:]):
            call(s, "CREATE_GROUP", "BAD_REQUEST", **dict(create, cid=value))
            call(s, "SEND_GROUP", "BAD_REQUEST", **dict(msg, cid=value))
        missing = str(2**63-1)
        call(s, "JOIN_GROUP", "NOT_FOUND", gid=missing)
        call(s, "SEND_GROUP", "NOT_FOUND", **dict(msg, gid=missing))
        gid = group(s, **create)
        require(group(s, **create) == gid, "creation retry")
        call(s, "CREATE_GROUP", "IDEMPOTENCY_CONFLICT", **dict(create, name=create["name"][:-1]))
        msg["gid"] = gid
        call(s, "SEND_GROUP", "EMPTY_GROUP", **msg)
        observe(gid, [user[1]])
        with ExitStack() as stack:
            peer = register(port)
            b = login(stack, port, peer)
            require(group(b, **create) != gid, "owner scope")
            group(b, gid=gid)
            mid = call(s, "SEND_GROUP", "STORED", **msg)
            check_page(b, user[1], gid, [(mid, msg["text"])])
            call(s, "SEND_GROUP", "IDEMPOTENCY_CONFLICT", **dict(msg, text=msg["text"][:-1]))
            call(s, "SEND_GROUP", "IDEMPOTENCY_CONFLICT", **dict(msg, gid=missing))
            call(s, "SEND_DM", "IDEMPOTENCY_CONFLICT", to=gid, cid=msg["cid"], text=msg["text"])
            dm = dict(to=peer[1], cid=key(), text=msg["text"])
            private_mid = call(s, "SEND_DM", "STORED", **dm)
            call(s, "SEND_GROUP", "IDEMPOTENCY_CONFLICT", **dict(msg, cid=dm["cid"], gid=peer[1]))
            page = request(b, "SYNC", after="0", limit=2)
            shared = {"from": user[1], "text": msg["text"]}
            require(page == dict(type="PAGE", next="2", more=False, items=[
                dict(seq="1", mid=str(mid), kind="group", target=gid, **shared),
                dict(seq="2", mid=str(private_mid), kind="dm", target=peer[1], **shared)
            ]), "mixed seq")
            # 普通成员可用自己的同名发送键，目标集合仅排除这次的发送者。
            reply = call(b, "SEND_GROUP", "STORED", **msg)
            require(reply != mid, "sender scope")
            check_page(s, peer[1], gid, [(reply, msg["text"])])
    print("validation auth create_scope binary_name empty key_space kind_conflict mixed member_send OK")


def race(*jobs):
    gate = Barrier(len(jobs), timeout=5)

    def run(job):
        gate.wait()
        return job()

    with ThreadPoolExecutor(len(jobs)) as pool:
        return list(pool.map(run, jobs))


def capacity(port):
    users = [register(port) for _ in range(33)]
    with ExitStack() as stack:
        sockets = [login(stack, port, u) for u in users]
        a = sockets[0]
        other = login(stack, port, users[0])
        create = dict(name="组", cid=key())
        gid, second = race(lambda: group(a, **create), lambda: group(other, **create))
        require(gid == second, "concurrent create")
        msg = dict(gid=gid, cid=key(), text=secrets.token_hex(8))
        call(sockets[-1], "SEND_GROUP", "FORBIDDEN", **msg)
        for sock in sockets[1:31]:
            group(sock, gid=gid)
        results = race(*(lambda s=s: request(s, "JOIN_GROUP", gid=gid) for s in sockets[-2:]))
        ok = dict(type="GROUP", gid=gid)
        full = dict(type="ERROR", code="GROUP_FULL", retryable=False)
        require(results in ([ok, full], [full, ok]), "last seat")
        winner = 31 + results.index(ok)
        loser = 31 + results.index(full)
        group(sockets[winner], gid=gid)
        group(a, gid=gid)
        call(sockets[loser], "SEND_GROUP", "FORBIDDEN", **msg)
        members = [user[1] for i, user in enumerate(users) if i != loser]
        observe(gid, members)
        mid, retry = race(lambda: call(a, "SEND_GROUP", "STORED", **msg),
                          lambda: call(other, "SEND_GROUP", "STORED", **msg))
        require(mid == retry, "concurrent send")
        observe(gid, members, mid, members[1:])
        check_page(sockets[loser], members[0], gid, [])
        print(f"A gid={gid} capacity=32 rejected=1 repeat=32 mid={mid} copies=31")


def terminals(port):
    users = [register(port) for _ in range(4)]
    ids = [user[1] for user in users]
    body = secrets.token_hex(10).encode()
    with ExitStack() as stack:
        def terminal(index):
            creds, uid = users[index]
            return stack.enter_context(closing(login_cli(port, creds, uid, creds["name"],
                                                         [body, creds["password"].encode()])))

        a, b, c = [terminal(i) for i in range(3)]
        reply = a.command("group-create 小组", b"GROUP gid=")
        gid = re.search(rb"gid=(\d+)", reply)[1].decode()
        create = re.search(rb"create_cid=([a-f0-9-]{36})", reply)[1].decode()
        joined = f"GROUP gid={gid}".encode()
        a.command("group-create-retry " + create, joined)
        for cli in b, c:
            cli.command("group-join " + gid, joined)
        c.quit()
        observe(gid, ids[:3])
        os.write(a.master, f"group-send {gid}\n".encode())
        a.read(b"Text: ")
        require(not termios.tcgetattr(a.master)[3] & termios.ECHO, "body echo")
        os.write(a.master, body + b"\n")
        stored = re.search(rb"STORED cid=([a-f0-9-]{36}) mid=(\d+)", a.read())
        require(stored, "CLI stored")
        cid, mid = (x.decode() for x in stored.groups())
        b.read(b"source=hint")
        c = terminal(2)
        c.command("status", b"received=1 after=1")
        d = terminal(3)
        d.command("group-join " + gid, joined)
        a.quit()
        a = terminal(0)
        a.command("retry " + cid, stored[0])
        a.command("pending", b"pending=0")
        for i, cli in enumerate((a, b, c, d)):
            cli.command("sync", b"rows=0")
            n = int(i in (1, 2))
            history = cli.command("history", f"received={n} after={n}".encode())
            line = f"seq=1 mid={mid} from={ids[0]} gid={gid}".encode()
            require(history.count(line) == n, "local history")
            cli.quit()
        observe(gid, ids, mid, ids[1:3])
        print(f"B gid={gid} users={','.join(ids)} mid={mid} hint=1 offline=1 retry=unchanged copies=0,1,1,0")


def controlled(port, mode):
    users = [register(port) for _ in range(3)]
    ids = [user[1] for user in users]
    with ExitStack() as stack, ThreadPoolExecutor(2) as pool:
        a, b, c = [login(stack, port, u) for u in users]
        a.settimeout(12)
        gid = group(a, cid=key(), name="锁")
        group(b, gid=gid)
        msg = dict(gid=gid, cid=key(), text=secrets.token_hex(8))

        def send():
            return call(a, "SEND_GROUP", "STORED", **msg)

        def join():
            return group(c, gid=gid)

        if mode == "fail":
            join()
        args = {"fail": [ids[2], ids[1]], "send": [ids[1]], "join": [ids[2]]}
        with subprocess.Popen([observer, "--" + mode, *args[mode]], stdout=subprocess.PIPE,
                              stdin=subprocess.PIPE, text=True) as lock:
            require(lock.stdout.readline() == "locked\n", "lock fixture")
            if mode == "fail":
                failed = pool.submit(request, a, "SEND_GROUP", **msg)
                require(lock.stdout.readline() == "first-held\n", "first recipient not locked")
                reply = failed.result(timeout=9)
                require(reply == dict(type="ERROR", code="TEMPORARY", retryable=True), "rollback response")
                lock.stdin.write("release\n")
                lock.stdin.flush()
            else:
                first = pool.submit(join if mode == "join" else send)
                require(lock.stdout.readline() == "first-held\n", "first group operation")
                second = pool.submit(send if mode == "join" else join)
                require(lock.stdout.readline() == "second-waiting\n", "second did not wait for group lock")
            require(lock.wait(timeout=5) == 0, "observer exit")
        if mode == "fail":
            observe(gid, ids)
            for s in (a, b, c):
                check_page(s, ids[0], gid, [])
            mid = send()
        else:
            joined, sent = (first, second) if mode == "join" else (second, first)
            require(joined.result() == gid, "join result")
            mid = sent.result()
        require(send() == mid, "retry mid")
        targets = ids[1:2] if mode == "send" else ids[1:]
        observe(gid, ids, mid, targets)
        check_page(c, ids[0], gid, [(mid, msg["text"])] if mode != "send" else [])
        print(f"C mode={mode} gid={gid} mid={mid} copies={len(targets)} retry=unchanged")


if __name__ == "__main__":
    case, server, migrate, observer = sys.argv[1:]
    subprocess.run([migrate, "db/migrations"], check=True, timeout=20)
    with node(server) as (_, port):
        if case == "C":
            for mode in ("join", "send"):
                controlled(port, mode)
        elif case == "rollback":
            controlled(port, "fail")
        else:
            {"validation": validation, "demo": demo, "A": capacity, "B": terminals}[case](port)
