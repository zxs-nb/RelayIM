"""M08 实际 TCP 请求、双 PTY 和双向并发，复用独占的项目实验库。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path
import secrets
import subprocess
import sys
from threading import Barrier
import time
import uuid

sys.path.insert(0, str(Path("tests/message").resolve()))
from integration import Terminal, call, node, read_uid, register, require, wire


def login(stack, port, account):
    creds, uid = account
    sock = stack.enter_context(wire.connect(port))
    require(call(sock, "LOGIN", "LOGGED_IN", **creds) == uid, "wrong uid")
    return sock


def exchange(sock, kind, expected, **fields):
    rid = secrets.token_hex(32)
    sock.sendall(wire.encode(dict(v=1, rid=rid, type=kind, **fields)))
    reply = wire.read_one(sock)
    require(reply == dict(v=1, rid=rid, **expected),
            f"{kind} expected {expected['type']}, got {reply.get('type')} {reply.get('code', '')} rows={len(reply.get('items', []))}")


def request(sock, peer, state="pending"):
    exchange(sock, "FRIEND_REQUEST", dict(type="FRIEND_STATE", peer=peer, state=state), to=peer)


def accept(sock, peer):
    exchange(sock, "FRIEND_ACCEPT", dict(type="FRIEND_STATE", peer=peer, state="accepted"), peer=peer)


def page(sock, items, after="0", limit=20, more=False):
    rows = [dict(peer=peer, state="accepted" if direction == "both" else "pending",
                 direction=direction) for peer, direction in items]
    exchange(sock, "FRIEND_LIST", dict(type="FRIENDS", items=rows, more=more,
             next=items[-1][0] if items else after), after=after, limit=limit)


def observe(a, b, owner, state):
    result = subprocess.check_output([observer, a, b], timeout=10, text=True)
    lo, hi = sorted((int(a), int(b)))
    require(result == f"{lo} {hi} {owner} {state}\n", "SQL pair count, owner or state")


def recovery(port):
    # 测试节点允许扩池，串行准备并留出 RESET 时间，使六次探测命中同一租约槽。
    alice = register(port)
    time.sleep(0.15)
    bob = register(port)
    a, b = alice[1], bob[1]
    with ExitStack() as stack:
        x = login(stack, port, alice)
        request(x, b)
        time.sleep(0.15)
        body = secrets.token_hex(8)
        mid = call(x, "SEND_DM", "STORED", to=b, text=body, cid=str(uuid.uuid4()))
        time.sleep(0.15)
        y = login(stack, port, bob)
        x.settimeout(7)
        with subprocess.Popen([observer, a, b, "--lock"], stdout=subprocess.PIPE, text=True) as lock:
            require(lock.stdout.readline() == "locked\n", "lock fixture")
            start = time.monotonic()
            exchange(x, "FRIEND_REQUEST", dict(type="ERROR", code="TEMPORARY", retryable=True), to=b)
            elapsed = time.monotonic() - start
            ids = lock.stdout.read().split()
            require(lock.wait() == 0 and len(ids) >= 2, "missing blocked or recovered connection")
        require(3.8 < elapsed < 5.4, "timeout must complete before unlock")
        observe(a, b, a, "pending")
        # 汇总六个独立探针，避免第一张空页掩盖同连接上其余命令的错误。
        failures = []
        item = {"seq": "1", "mid": str(mid), "from": a, "target": b, "kind": "dm", "text": body}
        probes = [
            ("FRIEND_LIST", lambda: page(y, [(a, "in")])),
            ("FRIEND_ACCEPT", lambda: accept(y, a)),
            ("FRIEND_REQUEST", lambda: request(x, b, "accepted")),
            ("SYNC", lambda: exchange(y, "SYNC", dict(type="PAGE", items=[item], next="1", more=False),
                                      after="0", limit=1)),
            ("LOGIN", lambda: exchange(stack.enter_context(wire.connect(port)), "LOGIN",
                                       dict(type="LOGGED_IN", uid=b, node="A"), **bob[0])),
            ("SEND_DM", lambda: call(x, "SEND_DM", "STORED", to=b, text=body, cid=str(uuid.uuid4()))),
        ]
        for name, check in probes:
            time.sleep(0.1)
            try:
                check()
            except RuntimeError as exc:
                failures.append(f"{name}: {exc}")
        print(f"ODKU TEMPORARY={elapsed:.2f}s connection={ids[0]} remaining={ids[1:]}")
        require(not failures and ids[0] not in ids[1:], f"desync or stale connection: {failures}")
        observe(a, b, a, "accepted")


def permissions(port):
    alice, bob, carol = [register(port) for _ in range(3)]
    a, b, c = alice[1], bob[1], carol[1]
    with ExitStack() as stack:
        x, y, z = [login(stack, port, user) for user in (alice, bob, carol)]
        request(x, b)
        call(x, "FRIEND_ACCEPT", "FORBIDDEN", peer=b)
        call(z, "FRIEND_ACCEPT", "NOT_FOUND", peer=a)
        call(z, "FRIEND_ACCEPT", "NOT_FOUND", peer=b)
        call(z, "FRIEND_ACCEPT", "BAD_REQUEST", peer=a, uid=b)
        observe(a, b, a, "pending")
        request(x, b)
        request(y, a)
        page(x, [(b, "out")])
        page(y, [(a, "in")])
        page(z, [])
        observe(a, b, a, "pending")
        accept(y, a)
        accept(y, a)
        request(x, b, "accepted")
        request(y, a, "accepted")
        call(x, "FRIEND_ACCEPT", "FORBIDDEN", peer=b)
        page(x, [(b, "both")])
        page(y, [(a, "both")])
        observe(a, b, a, "accepted")
        # 再由较大 uid 发起，检查授权依据是 requested_by，不依赖两端大小。
        request(z, b)
        call(z, "FRIEND_ACCEPT", "FORBIDDEN", peer=b)
        page(y, [(a, "both"), (c, "in")])
        accept(y, c)
        observe(b, c, c, "accepted")
        page(y, [(a, "both"), (c, "both")])
        call(z, "SEND_DM", "STORED", to=a, text=secrets.token_hex(4), cid=str(uuid.uuid4()))
        print(f"A uid={a},{b},{c} pending owner={a} accepted=2 nonfriend_dm=OK")


def validation(port):
    user, uid = register(port)
    end = str(2**63-1)
    with wire.connect(port) as s:
        for kind, fields in (("FRIEND_REQUEST", dict(to=uid)), ("FRIEND_ACCEPT", dict(peer=uid)),
                             ("FRIEND_LIST", dict(after="0", limit=1))):
            call(s, kind, "AUTH_REQUIRED", **fields)
            for key in ("uid", "sender_id", "requested_by"):
                call(s, kind, "BAD_REQUEST", **fields, **{key: uid})
        call(s, "LOGIN", "LOGGED_IN", **user)
        for bad in (None, 1, True, "", "00", "-1", "+1", "1 ", str(2**63)):
            call(s, "FRIEND_REQUEST", "BAD_REQUEST", to=bad)
            call(s, "FRIEND_ACCEPT", "BAD_REQUEST", peer=bad)
            call(s, "FRIEND_LIST", "BAD_REQUEST", after=bad, limit=1)
        for bad in (None, 0, 51, 1.0, "1", True):
            call(s, "FRIEND_LIST", "BAD_REQUEST", after="0", limit=bad)
        for kind, key in (("FRIEND_REQUEST", "to"), ("FRIEND_ACCEPT", "peer")):
            for value, code in (("0", "BAD_REQUEST"), (uid, "FORBIDDEN"), (end, "NOT_FOUND")):
                call(s, kind, code, **{key: value})
        page(s, [], end, 50)
        page(s, [])
        print("anonymous spoof decimal limit self missing max_cursor OK")


def race(port):
    users = []
    with ThreadPoolExecutor(2) as pool:
        for _ in range(20):
            left, right = register(port), register(port)
            users.extend((left, right))
            a, b = left[1], right[1]
            with ExitStack() as stack:
                x, y = login(stack, port, left), login(stack, port, right)
                gate = Barrier(2, timeout=5)

                def submit(sock, peer):
                    gate.wait()
                    request(sock, peer)

                jobs = [pool.submit(submit, x, b), pool.submit(submit, y, a)]
                for job in jobs:
                    job.result()
                row = subprocess.check_output([observer, a, b], timeout=10, text=True)
                require(row in (f"{a} {b} {a} pending\n", f"{a} {b} {b} pending\n"),
                        "expected exactly one pending row")
                first = row.split()[2] == a
                page(x, [(b, "out" if first else "in")])
                page(y, [(a, "in" if first else "out")])
    # 复用这 40 个账号，中心账号在 lo 和 hi 两侧均有邻居，原关系也必须出现在页中。
    center = users[18]
    with ExitStack() as stack:
        sock = login(stack, port, center)
        rows = []
        for i, user in enumerate(users):
            if user == center:
                continue
            peer = user[1]
            if i == 19:
                owner = subprocess.check_output([observer, center[1], peer], text=True, timeout=10).split()[2]
                rows.append((peer, "out" if owner == center[1] else "in"))
            else:
                request(sock, peer)
                rows.append((peer, "out"))
        for size in (1, 7, 13, 50):
            after = "0"
            for start in range(0, len(rows), size):
                part = rows[start:start+size]
                page(sock, part, after, size, start+size < len(rows))
                after = part[-1][0]
            page(sock, [], after, size)
        print(f"C rounds=20 pairs=20 first={users[0][1]} last={users[-1][1]} "
              f"center={center[1]} peers=39 limits=1,7,13,50")
    # 补充 FRIEND_REQUEST vs FRIEND_ACCEPT 以及 4 路 pending 并发交错回归（O2）。
    def raw_call(sock, kind, **fields):
        rid = secrets.token_hex(16)
        sock.sendall(wire.encode(dict(v=1, rid=rid, type=kind, **fields)))
        reply = wire.read_one(sock)
        require(reply.get("v") == 1 and reply.get("rid") == rid, "envelope mismatch")
        return reply

    not_found_count = 0
    accepted_first_count = 0
    with ThreadPoolExecutor(4) as pool:
        for _ in range(10):
            left, right = register(port), register(port)
            a, b = left[1], right[1]
            with ExitStack() as stack:
                x1 = login(stack, port, left)
                y1 = login(stack, port, right)
                gate2 = Barrier(2, timeout=5)

                def run_req(sock, peer):
                    gate2.wait()
                    return raw_call(sock, "FRIEND_REQUEST", to=peer)

                def run_acc(sock, peer):
                    gate2.wait()
                    return raw_call(sock, "FRIEND_ACCEPT", peer=peer)

                f_req = pool.submit(run_req, x1, b)
                f_acc = pool.submit(run_acc, y1, a)
                r_req, r_acc = f_req.result(), f_acc.result()
                require(r_req.get("type") == "FRIEND_STATE" and r_req.get("peer") == b
                        and r_req.get("state") in ("pending", "accepted"), "concurrent req")
                if r_acc.get("type") == "ERROR":
                    require(r_acc.get("code") == "NOT_FOUND" and r_acc.get("retryable") is False,
                            "expected NOT_FOUND before insert")
                    not_found_count += 1
                    observe(a, b, a, "pending")
                else:
                    require(r_acc.get("type") == "FRIEND_STATE" and r_acc.get("peer") == a
                            and r_acc.get("state") == "accepted", "expected accepted after insert")
                    accepted_first_count += 1
                    observe(a, b, a, "accepted")

                x2 = login(stack, port, left)
                y2 = login(stack, port, right)
                gate4 = Barrier(4, timeout=5)

                def go(sock, kind, **fields):
                    gate4.wait()
                    return raw_call(sock, kind, **fields)

                jobs = [
                    pool.submit(go, y1, "FRIEND_ACCEPT", peer=a),
                    pool.submit(go, y2, "FRIEND_ACCEPT", peer=a),
                    pool.submit(go, x1, "FRIEND_ACCEPT", peer=b),
                    pool.submit(go, x2, "FRIEND_REQUEST", to=b),
                ]
                ry1, ry2, rx1, rx2 = [job.result() for job in jobs]
                require(ry1.get("type") == "FRIEND_STATE" and ry1.get("peer") == a
                        and ry1.get("state") == "accepted", "y1 accept")
                require(ry2.get("type") == "FRIEND_STATE" and ry2.get("peer") == a
                        and ry2.get("state") == "accepted", "y2 accept")
                require(rx1.get("type") == "ERROR" and rx1.get("code") == "FORBIDDEN"
                        and rx1.get("retryable") is False, "requester accept must be FORBIDDEN")
                require(rx2.get("type") == "FRIEND_STATE" and rx2.get("peer") == b
                        and rx2.get("state") in ("pending", "accepted"), "x2 request")
                observe(a, b, a, "accepted")
    print(f"C interleave_rounds=10 not_found={not_found_count} accepted={accepted_first_count} "
          f"requester_forbidden=10/10")


def terminals(port):
    with ExitStack() as stack:
        def start():
            name = "m08_" + secrets.token_hex(6)
            password = secrets.token_hex(16).encode()
            cli = Terminal(str(port), None, [password], name)
            stack.callback(cli.close)
            cli.read()
            cli.command("friends", "请先登录".encode())
            uid = read_uid(cli.command("register " + name, b"REGISTERED", password))[4:].decode()
            return cli, name, uid, password

        x, alice, a, px = start()
        y, bob, b, py = start()
        x.command("login " + alice, b"LOGGED_IN", px)
        require(not subprocess.check_output([observer, a, b], timeout=10), "expected fresh pair")
        x.command("friends 00 1", b"LIMIT")
        x.command("friend-request 0", b"UID")
        x.command("friend-accept " + b, b"ERROR NOT_FOUND")
        x.command("friend-request " + b, f"FRIEND_STATE peer={b} state=pending".encode())
        x.command("friend-accept " + b, b"ERROR FORBIDDEN")
        x.command("friends", f"peer={b} state=pending direction=out".encode())
        observe(a, b, a, "pending")
        y.command("login " + bob, b"LOGGED_IN", py)
        y.command("friends 0 1", f"peer={a} state=pending direction=in".encode())
        for _ in range(2):
            y.command("friend-accept " + a, f"FRIEND_STATE peer={a} state=accepted".encode())
        for cli, peer in ((x, b), (y, a)):
            cli.command("friends", f"peer={peer} state=accepted direction=both".encode())
            cli.command("friends " + peer + " 1", f"rows=0 next={peer} more=False".encode())
            cli.quit()
        observe(a, b, a, "accepted")
        print(f"B {alice}={a} {bob}={b} pending=out,in accepted=both repeat=1")


if __name__ == "__main__":
    case, server, migrate, observer = sys.argv[1:]
    subprocess.run([migrate, "db/migrations"], check=True, timeout=20)
    with node(server) as (_, port):
        {"A": permissions, "B": terminals, "C": race, "validation": validation, "recovery": recovery}[case](port)
