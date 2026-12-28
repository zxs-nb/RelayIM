"""受控 TCP 对端，验证真实 CLI 调度、丢提示、旧响应和 dirty 合并。"""
from contextlib import closing
import os
from pathlib import Path
import secrets
import select
import socket
import sys
import time

sys.path.insert(0, str(Path("tests/auth").resolve()))
sys.path.insert(0, str(Path("tools").resolve()))
from cli_test import Terminal, require
import wire


def expect(sock, kind, after=None):
    request = wire.read_one(sock)
    require(request["type"] == kind, "unexpected request")
    if after is not None:
        require(request["after"] == str(after) and request["limit"] == 20, "wrong progress")
    return request["rid"]


def reply(rid, seq, more=False):
    item = {"seq": str(seq), "mid": str(seq), "from": "1", "target": "2", "kind": "dm", "text": "x"}
    return wire.encode(dict(v=1, type="PAGE", rid=rid, items=[item], next=str(seq), more=more))


profile = "m06_" + secrets.token_hex(6)
password = secrets.token_hex(16).encode()
hint = wire.encode(dict(v=1, type="CHANGED"))
with socket.create_server(("127.0.0.1", 0)) as listener, closing(
        Terminal(str(listener.getsockname()[1]), None, [password], profile)) as cli:
    listener.settimeout(5)
    with listener.accept()[0] as sock:
        sock.settimeout(8)
        cli.read()
        os.write(cli.master, b"login bob\n")
        cli.read(b"Password: ")
        os.write(cli.master, password + b"\n")
        rid = expect(sock, "LOGIN")
        sock.sendall(wire.encode(dict(v=1, type="LOGGED_IN", rid=rid, uid="2", node="A")))
        first = expect(sock, "SYNC", 0)
        sock.sendall(hint * 3 + reply("old", 8))
        require(not select.select([sock], [], [], 0.15)[0], "overlapping SYNC")
        sock.sendall(reply(first, 1))
        second = expect(sock, "SYNC", 1)
        require(second != first, "rid reused")
        sock.sendall(reply(second, 2, True))
        third = expect(sock, "SYNC", 2)
        sock.sendall(reply(third, 3))
        cli.read()
        # 不发任何提示或键盘输入。下一次拉取只能来自周期。
        start = time.monotonic()
        periodic = expect(sock, "SYNC", 3)
        elapsed = time.monotonic() - start
        require(4.8 <= elapsed < 7.5, "unexpected period")
        sock.sendall(reply(periodic, 4))
        cli.read(b"next=4")
        sock.sendall(hint)
        sock.settimeout(3)
        immediate = expect(sock, "SYNC", 4)
        sock.sendall(reply(immediate, 5))
        cli.read(b"next=5")
        os.write(cli.master, b"status\n")
        ping = expect(sock, "PING")
        sock.sendall(hint + wire.encode(dict(v=1, type="PONG", rid=ping)))
        require(b"received=5 after=5" in cli.read(), "interleaved hint")
        rid = expect(sock, "SYNC", 5)
        sock.sendall(reply(rid, 7))
        cli.read("保留原进度".encode())
        sock.settimeout(8)
        retry = expect(sock, "SYNC", 5)
        sock.sendall(reply(retry, 6))
        cli.read(b"next=6")
        cli.command("history", b"received=6 after=6")
        cli.quit()
        print(f"dirty=merged stale=ignored periodic={elapsed:.2f}s hint=immediate gap=retry")
