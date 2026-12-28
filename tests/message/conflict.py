"""仅供 M05-B。用已经收到 STORED 的本地记录生成一次同键不同正文的请求。"""
import argparse
from contextlib import closing
from pathlib import Path
import re
import secrets
import sqlite3
import sys

sys.path.insert(0, str(Path("clients/cli").resolve()))
import main
import wire


def probe(sock, profile, account, cid):
    path = Path("build/cli") / (profile + ".sqlite3")
    with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        row = db.execute("""SELECT target,body FROM pending
            WHERE account=? AND cid=? AND state='stored'""", (account, cid)).fetchone()
    if not row:
        raise RuntimeError("没有匹配的已确认记录")
    rid = secrets.token_hex(8)
    text = row[1] + " " if len(row[1].encode()) < 4096 else row[1][:-1]
    sock.sendall(wire.encode(dict(v=1, type="SEND_DM", rid=rid, cid=cid, to=row[0], text=text)))
    if wire.read_one(sock) != dict(v=1, type="ERROR", rid=rid, code="IDEMPOTENCY_CONFLICT", retryable=False):
        raise RuntimeError("未得到预期的冲突")
    print(f"rid={rid} ERROR IDEMPOTENCY_CONFLICT")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=9101)
    parser.add_argument("profile")
    parser.add_argument("name")
    parser.add_argument("cid")
    args = parser.parse_args()
    if not re.fullmatch("[a-z0-9_]{1,32}", args.profile) or not sys.stdin.isatty():
        sys.exit("需要有效 profile 和交互终端")
    with wire.connect(args.port) as sock:
        result = main.request(sock, "LOGIN", args.name)
        if not result:
            sys.exit(1)
        probe(sock, args.profile, f"{args.name}:{result[0]}", args.cid)
