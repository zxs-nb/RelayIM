"""M04 回环实验客户端。只从关闭回显的终端采集测试口令。"""
import argparse
import getpass
from pathlib import Path
import re
import secrets
import select
import sys
import warnings

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import wire

HELP = "register NAME | login NAME | status | ping | help | quit"
ERRORS = {"BAD_REQUEST", "AUTH_FAILED", "NAME_TAKEN", "ALREADY_LOGGED_IN",
          "BUSY", "TEMPORARY", "UNKNOWN", "UNSUPPORTED_VERSION"}


def request(sock, kind, name=None):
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
    reply = wire.read_one(sock)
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
    if not re.fullmatch(r"[1-9][0-9]{0,18}", uid) or int(uid) >= 2**63:
        raise ValueError
    detail = f"rid={rid} {result} name={name} uid={uid}"
    if kind == "LOGIN":
        node = reply.get("node")
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", node):
            raise ValueError
        detail += f" node={node}"
    print(detail)
    return detail.split(" ", 1)[1]


def interact(sock, profile):
    state = "anonymous"
    print(f"profile={profile}  {HELP}")
    while True:
        print("relay> ", end="", flush=True)
        while not select.select([sys.stdin], [], [], 20)[0]:
            if not request(sock, "PING"):
                raise ValueError
        line = sys.stdin.readline()
        args = line.split()
        if not line or args == ["quit"]:
            return
        if args == ["help"]:
            print(HELP)
        elif args in (["status"], ["ping"]):
            pong = request(sock, "PING")
            if pong:
                print(pong, state if args == ["status"] else "")
        elif (len(args) == 2 and args[0] in ("register", "login")
              and re.fullmatch(r"[a-z0-9_]{3,32}", args[1])):
            result = request(sock, args[0].upper(), args[1])
            if args[0] == "login" and result:
                state = result
        else:
            print(HELP)


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--port", type=int, default=9101)
    parser.add_argument("--profile", default="lab")
    args, extra = parser.parse_known_args()
    if extra:
        parser.error("只接受 --port 和 --profile")
    if not re.fullmatch(r"[a-z0-9_]{1,32}", args.profile) or not 1 <= args.port <= 65535:
        parser.error("invalid port or profile")
    if not sys.stdin.isatty():
        sys.exit("需要可关闭回显的交互终端")
    try:
        with wire.connect(args.port) as sock:
            sock.settimeout(15)
            interact(sock, args.profile)
    except (EOFError, OSError, ValueError, TypeError, getpass.GetPassWarning, KeyboardInterrupt):
        sys.exit("输入或连接中断，请重新连接并核对账号状态")


if __name__ == "__main__":
    main()
