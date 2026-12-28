"""M06-A、B、C，真实回环节点与独立 SQLite profile。"""
from contextlib import closing
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import tempfile
import termios
import uuid

from reverse import node, page, register, call, require, reverse, wire
from integration import login_cli, outbox
import inbox


def send(sock, target, text):
    return str(call(sock, "SEND_DM", "STORED", to=target, text=text, cid=str(uuid.uuid4())))


def pages(port):
    sender, uid = register(port)
    receiver, target = register(port)
    account = receiver["name"] + ":" + target
    with wire.connect(port) as client, tempfile.TemporaryDirectory() as tmp, \
            closing(outbox.open_db(Path(tmp) / "profile.sqlite3")) as db:
        inbox.prepare(db)
        call(client, "SYNC", "AUTH_REQUIRED", after="0", limit=20)
        call(client, "LOGIN", "LOGGED_IN", **sender)
        for after in (None, 0, "", "00", "-1", "1 ", "+1", "9223372036854775808"):
            call(client, "SYNC", "BAD_REQUEST", after=after, limit=1)
        for limit in (None, True, 0, 51, "20", 20.0):
            call(client, "SYNC", "BAD_REQUEST", after="0", limit=limit)
        call(client, "SYNC", "BAD_REQUEST", after="0", limit=1, uid=target)
        end = str(2**63-1)
        empty = page(client, end, 1)
        require(empty["items"] == [] and empty["next"] == end and not empty["more"], "empty page")
        bodies = [secrets.token_hex(5) + "界\x00 " for _ in range(53)]
        mids = [send(client, target, text) for text in bodies]
        require(not page(client, 0)["items"], "sender read other inbox or got hint")
        with wire.connect(port) as recv:
            call(recv, "LOGIN", "LOGGED_IN", **receiver)
            for start, count in ((0, 20), (20, 20), (40, 13), (0, 20)):
                reply = page(recv, start)
                expected = [{"seq": str(i+1), "mid": mids[i], "from": uid, "kind": "dm",
                             "target": target, "text": bodies[i]} for i in range(start, start+count)]
                require(reply["items"] == expected and reply["more"] is (count == 20), "page mismatch")
                inbox.apply(db, account, start, 20, reply)
            require(inbox.cursor(db, account) == 53 and
                    db.execute("SELECT COUNT(*) FROM received").fetchone() == (53,), "replayed page")
            print(f"A sender={uid} target={target} pages=20,20,13 replay=53 cursor=53")
        long = "\x01" * 4096
        expected = [send(client, target, long) for _ in range(5)]
        with wire.connect(port) as recv, wire.connect(port) as second:
            for device in (recv, second):
                call(device, "LOGIN", "LOGGED_IN", **receiver)
            for start, count in ((53, 2), (55, 2), (57, 1)):
                reply = page(recv, start, 50)
                require(len(reply["items"]) == count and reply["more"] is (count == 2)
                        and all(row["text"] == long for row in reply["items"])
                        and [row["mid"] for row in reply["items"]] == expected[start-53:start-53+count],
                        "escaped page budget")
                inbox.apply(db, account, start, 50, reply)
            mid = send(client, target, "x")
            for device in (recv, second):
                require(wire.read_one(device) == dict(v=1, type="CHANGED"), "wrong hint")
                last = page(device, 58, 1)
                require(last["next"] == "59" and last["items"][0]["mid"] == mid and
                        last["more"] is False, "exact limit or hint before commit")
            print("C escaped=2,2,1 hints=2 exact_limit=OK")


def exact_frame(port):
    sender, uid = register(port)
    receiver, target = register(port)
    with wire.connect(port) as client, wire.connect(port) as recv:
        call(client, "LOGIN", "LOGGED_IN", **sender)
        rows = []
        for n in range(1, 4):
            rows.append({"seq": str(n), "mid": "1", "from": uid, "kind": "dm",
                         "target": target, "text": ""})
        expected = dict(v=1, type="PAGE", rid="", items=rows, next="3", more=False)

        def size():
            return len(json.dumps(expected, separators=(",", ":")).encode())

        # 控制转义量，给最后一个实际 mid 的位数变化留出 rid 余量。
        for row in rows[:2]:
            row["text"] = "\x01" * 4096
            row["mid"] = send(client, target, row["text"])
        controls, plain = divmod(65536 - size() - 40, 6)
        rows[2]["text"] = "\x01" * controls + "x" * plain
        rows[2]["mid"] = send(client, target, rows[2]["text"])
        call(recv, "LOGIN", "LOGGED_IN", **receiver)
        length = 65536 - size()
        for extra in (0, 1):
            rid = secrets.token_hex(32)[:length + extra]
            expected["rid"] = rid
            require(size() == 65536 + extra, "bad boundary fixture")
            recv.sendall(wire.encode(dict(v=1, type="SYNC", rid=rid, after="0", limit=3)))
            actual = wire.read_one(recv)
            want = dict(expected, items=rows[:2], next="2", more=True) if extra else expected
            require(actual == want, "exact JSON byte budget")
        require(page(recv, 2)["items"] == rows[2:], "truncated item lost")
        print("C body=65536 rows=3 body_if_full=65537 rows=2 resume=1")


def rehearse(port):
    sender, uid = register(port)
    receiver, target = register(port)
    profile = receiver["name"]
    bodies = [secrets.token_hex(8).encode() for _ in range(3)]
    inputs = bodies + [sender["password"].encode(), receiver["password"].encode()]
    with closing(login_cli(port, receiver, target, profile, inputs)) as cli:
        cli.command("status", b"received=0 after=0")
        cli.quit()
    mids = []
    with closing(login_cli(port, sender, uid, sender["name"], inputs)) as cli:
        for body in bodies:
            os.write(cli.master, f"dm {target}\n".encode())
            cli.read(b"Text: ")
            require(not termios.tcgetattr(cli.master)[3] & termios.ECHO, "echo enabled")
            os.write(cli.master, body + b"\n")
            stored = re.search(rb"STORED cid=[a-f0-9-]+ mid=(\d+)", cli.read())
            require(stored, "no STORED")
            mids.append(int(stored[1]))
        cli.quit()
    for device in (profile, profile, profile + "_new"):
        with closing(login_cli(port, receiver, target, device, inputs)) as cli:
            history = cli.command("history", b"received=3 after=3")
            actual = re.findall(rb"seq=(\d+) mid=(\d+) from=(\d+)", history)
            require([(int(s), int(m), int(f)) for s, m, f in actual] ==
                    [(i+1, mid, int(uid)) for i, mid in enumerate(mids)], "local history")
            cli.command("sync 20", b"after=3 rows=0 next=3 more=False")
            cli.command("status", b"received=3 after=3")
            cli.quit()
    print(f"B profile={profile} sender={uid} target={target} mids={mids} seq=1..3 reconnect=3 new=3")


if __name__ == "__main__":
    server, migrate, helper = sys.argv[1:]
    subprocess.run([migrate, "db/migrations"], check=True, timeout=20)
    with node(server) as (_, port):
        pages(port)
        exact_frame(port)
        rehearse(port)
        reverse(port, helper)
