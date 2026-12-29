"""三个独立 TCP 客户端。先发再加与先加再发各走一次，拉取只看收件箱。"""
from contextlib import ExitStack
from pathlib import Path
import secrets
import sys
import uuid

sys.path.insert(0, str(Path("tests/message").resolve()))
from integration import call, node, outbox, register, require, wire


def key():
    return str(uuid.uuid4())


def login(stack, port, account):
    sock = stack.enter_context(wire.connect(port))
    require(call(sock, "LOGIN", "LOGGED_IN", **account[0]) == account[1], "login uid")
    return sock


def request(sock, command, **fields):
    rid = secrets.token_hex(8)
    sock.sendall(wire.encode(dict(v=1, rid=rid, type=command, **fields)))
    reply = wire.read_one(sock)
    while reply == dict(v=1, type="CHANGED"):
        reply = wire.read_one(sock)
    require(reply.pop("rid") == rid and reply.pop("v") == 1, "envelope")
    return reply


def group(sock, **fields):
    kind = "JOIN_GROUP" if "gid" in fields else "CREATE_GROUP"
    reply = request(sock, kind, **fields)
    gid = reply.get("gid")
    require(outbox.valid_id(gid) and reply == dict(type="GROUP", gid=fields.get("gid", gid)),
            f"{kind} expected GROUP, got {reply.get('code')}")
    return gid


def check_page(sock, sender, gid, messages):
    items = [dict(seq=str(i), mid=str(mid), kind="group", target=gid, text=text, **{"from": sender})
             for i, (mid, text) in enumerate(messages, 1)]
    require(request(sock, "SYNC", after="0", limit=50) ==
            dict(type="PAGE", items=items, more=False, next=str(len(items))), "group page mismatch")


def demo(port):
    with ExitStack() as stack:
        users = [register(port) for _ in range(3)]
        a, b, c = [login(stack, port, u) for u in users]
        sender = users[0][1]
        gid = group(a, cid=key(), name="小组")
        group(b, gid=gid)
        msg = dict(gid=gid, cid=key(), text=secrets.token_hex(8))
        call(c, "SEND_GROUP", "FORBIDDEN", **msg)
        old = call(a, "SEND_GROUP", "STORED", **msg)
        group(c, gid=gid)
        require(call(a, "SEND_GROUP", "STORED", **msg) == old, "changed mid")
        new = call(a, "SEND_GROUP", "STORED", **dict(msg, cid=key()))
        check_page(a, sender, gid, [])
        check_page(b, sender, gid, [(old, msg["text"]), (new, msg["text"])])
        check_page(c, sender, gid, [(new, msg["text"])])
        print(f"gid={gid} mids={old},{new} replay=same copies=0,2,1")


if __name__ == "__main__":
    with node(sys.argv[1]) as (_, port):
        demo(port)
