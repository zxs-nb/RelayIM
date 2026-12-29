"""回环实验客户端。只从关闭回显的终端采集测试口令。"""
import argparse
from contextlib import ExitStack, closing
import sqlite3
import getpass
from pathlib import Path
import re
import secrets
import select
import sys
import warnings

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import wire
import outbox
import inbox
import friends
import groups

HELP = "register NAME | login NAME | dm UID [TEXT] | retry CID | pending | sync [LIMIT] | history | friend-request UID | friend-accept UID | friends [AFTER [LIMIT]] | group-create NAME | group-create-retry CID | group-join GID | group-send GID [TEXT] | status | ping | help | quit"
ERRORS = {"BAD_REQUEST", "AUTH_FAILED", "NAME_TAKEN", "ALREADY_LOGGED_IN",
          "BUSY", "TEMPORARY", "UNKNOWN", "UNSUPPORTED_VERSION"}


def request(sock, kind, name=None, receiver=None, expected_node=None):
    rid = secrets.token_hex(8)
    msg = dict(v=1, type=kind, rid=rid)
    if name is not None:
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            password = getpass.getpass("Password: ")
        if not 12 <= len(password.encode()) <= 128:
            print("口令需为 12 至 128 字节")
            return None
        msg.update(name=name, password=password)
    sock.sendall(wire.encode(msg))
    reply = receiver.read_reply(sock, rid) if receiver else wire.read_one(sock)
    if not isinstance(reply, dict) or reply.get("rid") != rid or reply.get("v") != 1:
        raise ValueError
    result = reply.get("type")
    if result == "ERROR" and reply.get("code") in ERRORS:
        print(f"rid={rid} ERROR {reply['code']}")
        return None
    if result != {"REGISTER": "REGISTERED", "LOGIN": "LOGGED_IN", "PING": "PONG"}[kind]:
        raise ValueError
    if kind == "PING":
        return f"rid={rid} PONG"
    uid = reply.get("uid")
    if not outbox.valid_id(uid):
        raise ValueError
    detail = f"rid={rid} {result} name={name} uid={uid}"
    if kind == "LOGIN":
        node = reply.get("node")
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", node):
            raise ValueError
        if expected_node and node != expected_node:
            sys.exit("登录节点与指定节点不符")
        detail += f" node={node}"
    print(detail)
    return uid, detail.split(" ", 1)[1]


def interact(sock, profile, node=None, period=None):
    with ExitStack() as resources:
        command_loop(sock, profile, resources, node, period)


def command_loop(sock, profile, resources, node, period):
    state = "anonymous"
    receiver = None
    print(f"profile={profile}  {HELP}")
    while True:
        print("relay> ", end="", flush=True)
        while True:
            if receiver and not receiver.wait():
                receiver.pull(sock)
            ready, _, _ = select.select([sys.stdin, sock] if receiver else [sys.stdin],
                                        [], [], min(20, receiver.wait()) if receiver else 20)
            if sock in ready:
                receiver.notice(wire.read_one(sock))
            if sys.stdin in ready:
                break
            # 长周期实验仍用心跳保活，不改变 SYNC 截止时间。
            if not ready and (not receiver or receiver.wait() > 0) and not request(
                    sock, "PING", receiver=receiver):
                raise ValueError
        line = sys.stdin.readline()
        args = line.split()
        if not line or args == ["quit"]:
            return
        if args == ["help"]:
            print(HELP)
        elif args in (["status"], ["ping"]):
            pong = request(sock, "PING", receiver=receiver)
            if pong:
                detail = state + (" " + receiver.summary() if receiver else "")
                print(pong, detail if args == ["status"] else "")
        elif (len(args) == 2 and args[0] in ("register", "login")
              and re.fullmatch(r"[a-z0-9_]{3,32}", args[1])):
            result = request(sock, args[0].upper(), args[1], receiver, expected_node=node)
            if args[0] == "login" and result:
                uid, state = result
                account = f"{args[1]}:{uid}"
                path = Path(__file__).resolve().parents[2] / "build" / "cli" / (profile + ".sqlite3")
                db = resources.enter_context(closing(outbox.open_db(path)))
                receiver = inbox.Inbox(db, account, period)
                receiver.pull(sock, source="login")
        elif args and args[0] in ("group-create", "group-create-retry", "group-join"):
            if receiver:
                groups.command(sock, receiver, line.lstrip().rstrip("\n"))
            else:
                print("请先登录")
        elif args and args[0] in ("friend-request", "friend-accept", "friends"):
            if receiver:
                friends.command(sock, receiver, args)
            else:
                print("请先登录")
        elif args and args[0] in ("sync", "history"):
            if not receiver:
                print("请先登录")
            elif args == ["history"]:
                receiver.history()
            elif args == ["sync"] or (len(args) == 2 and args[0] == "sync"
                                      and re.fullmatch(r"[1-9]|[1-4][0-9]|50", args[1])):
                receiver.pull(sock, int(args[1]) if len(args) == 2 else 20, verbose=True, source="manual")
            else:
                print(HELP)
        elif args and args[0] in ("dm", "group-send", "retry", "pending"):
            if not receiver:
                print("请先登录")
                continue
            db, account = receiver.db, receiver.account
            if args == ["pending"]:
                keys = outbox.pending(db, account)
                print(f"pending={len(keys)}", *keys)
            elif args[0] == "retry" and len(args) == 2:
                outbox.send(sock, db, account, args[1], receiver)
            else:
                match = re.fullmatch(r"(?:dm|group-send) ([0-9]+)(?: (.*))?", line.rstrip("\n"))
                if not match or not outbox.valid_id(match[1]):
                    print(HELP)
                    continue
                body = match[2]
                if body is None:
                    with warnings.catch_warnings():
                        warnings.simplefilter("error", getpass.GetPassWarning)
                        body = getpass.getpass("Text: ")
                if not 1 <= len(body.encode()) <= 4096:
                    print("正文需为 1 至 4096 字节")
                    continue
                kind = "group" if args[0] == "group-send" else "dm"
                cid = outbox.enqueue(db, account, match[1], body, kind)
                outbox.send(sock, db, account, cid, receiver)
        else:
            print(HELP)


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--port", type=int)
    parser.add_argument("--node", choices=("A", "B"), help="指定接入节点，默认端口 A=9101、B=9102")
    parser.add_argument("--sync-seconds", type=int, help="固定同步间隔 1 至 60 秒，默认 5 至 6 秒抖动")
    parser.add_argument("--profile", default="lab")
    args, extra = parser.parse_known_args()
    if extra:
        parser.error("未知选项")
    if args.port is None:
        args.port = 9102 if args.node == "B" else 9101
    if args.sync_seconds is not None and not 1 <= args.sync_seconds <= 60:
        parser.error("同步周期超出范围")
    if not re.fullmatch(r"[a-z0-9_]{1,32}", args.profile) or not 1 <= args.port <= 65535:
        parser.error("invalid port or profile")
    if not sys.stdin.isatty():
        sys.exit("需要可关闭回显的交互终端")
    try:
        with wire.connect(args.port) as sock:
            sock.settimeout(15)
            interact(sock, args.profile, args.node, args.sync_seconds)
    except sqlite3.Error:
        sys.exit("本地数据库操作失败，检查磁盘空间和权限，重新登录后核对 pending")
    except (EOFError, OSError, ValueError, TypeError, getpass.GetPassWarning, KeyboardInterrupt):
        sys.exit("输入或连接中断，请重新连接并核对账号状态与 pending")


if __name__ == "__main__":
    main()
