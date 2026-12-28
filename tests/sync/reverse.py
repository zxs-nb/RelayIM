"""最小反例。两个发送者先分配后提交，基线只验证 SQL，接入后同时验证真实 PAGE。"""
from pathlib import Path
import subprocess
import sys
import uuid

sys.path.insert(0, str(Path("tests/message").resolve()))
from integration import node, register, call, require, wire


def page(sock, after, limit=20):
    rid = uuid.uuid4().hex * 2
    sock.sendall(wire.encode(dict(v=1, type="SYNC", rid=rid, after=str(after), limit=limit)))
    reply = wire.read_one(sock)
    require(reply.get("rid") == rid and reply.get("v") == 1 and reply.get("type") == "PAGE",
            "valid SYNC did not return PAGE")
    return reply


def reverse(port, helper, sql_only=False):
    _, a = register(port)
    sender, _ = register(port)
    receiver, target = register(port)
    with wire.connect(port) as send, wire.connect(port) as recv:
        call(send, "LOGIN", "LOGGED_IN", **sender)
        call(recv, "LOGIN", "LOGGED_IN", **receiver)
        with subprocess.Popen([helper, a, target, str(uuid.uuid4())], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True) as first:
            print(first.stdout.readline().strip())
            small = int(first.stdout.readline())
            large = call(send, "SEND_DM", "STORED", to=target, text="b", cid=str(uuid.uuid4()))
            if not sql_only:
                require(wire.read_one(recv) == dict(v=1, type="CHANGED"), "missing local hint")
                one = page(recv, 0)
                require(one["next"] == "1" and not one["more"] and
                        [i["mid"] for i in one["items"]] == [str(large)], "uncommitted visible")
            result = first.communicate(str(large) + "\n", timeout=10)[0]
            require(first.returncode == 0 and result == "mid_filter=0 seq_filter=1\n", "SQL ordering")
            if not sql_only:
                two = page(recv, 1)
                require(two["next"] == "2" and not two["more"] and
                        [i["mid"] for i in two["items"]] == [str(small)], "missed late commit")
            print(f"target={target} seq_order={large},{small} {result.strip()}")


if __name__ == "__main__":
    server, helper, *options = sys.argv[1:]
    with node(server) as (_, port):
        reverse(port, helper, options == ["--sql-only"])
