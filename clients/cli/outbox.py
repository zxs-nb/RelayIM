"""每个 profile 一个 SQLite 文件。所有网络操作均在本地事务之外。"""
import random
import re
import secrets
import sqlite3
import time
import uuid

import wire

TRANSIENT = {"BUSY", "TEMPORARY", "UNKNOWN"}
REJECTED = {"BAD_REQUEST", "AUTH_REQUIRED", "FORBIDDEN", "EMPTY_GROUP", "NOT_FOUND", "IDEMPOTENCY_CONFLICT"}


def valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[1-9][0-9]{0,18}", value) and int(value) < 2**63


def open_db(path):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    path.touch(mode=0o600, exist_ok=True)
    db = sqlite3.connect(path)
    db.execute("PRAGMA synchronous=FULL")
    db.execute("""CREATE TABLE IF NOT EXISTS pending(
        account TEXT NOT NULL, cid TEXT NOT NULL, kind TEXT NOT NULL, target TEXT NOT NULL,
        body TEXT NOT NULL, state TEXT NOT NULL, mid TEXT, PRIMARY KEY(account,cid))""")
    return db


def enqueue(db, account, target, body, kind="dm"):
    if kind not in ("dm", "group"):
        raise ValueError
    cid = str(uuid.uuid4())
    with db:
        db.execute("INSERT INTO pending VALUES(?,?,?,?,?,'pending',NULL)",
                   (account, cid, kind, target, body))
    return cid


def pending(db, account):
    return [row[0] for row in db.execute(
        "SELECT cid FROM pending WHERE account=? AND state='pending' ORDER BY rowid", (account,))]


def send(sock, db, account, cid, receiver=None):
    row = db.execute("SELECT kind,target,body FROM pending WHERE account=? AND cid=?",
                     (account, cid)).fetchone()
    if not row:
        print("当前账号无此待发或已发送记录")
        return
    kind, target, body = row
    if kind not in ("dm", "group") or not valid_id(target):
        raise ValueError
    field = "gid" if kind == "group" else "to"
    command = "SEND_GROUP" if kind == "group" else "SEND_DM"
    print(f"cid={cid} {field}={target}", flush=True)
    deadline = time.monotonic() + 15
    for attempt in range(7):
        rid = secrets.token_hex(8)
        sock.sendall(wire.encode(dict(v=1, type=command, rid=rid, cid=cid, text=body, **{field: target})))
        reply = receiver.read_reply(sock, rid) if receiver else wire.read_one(sock)
        if (not isinstance(reply, dict) or reply.get("rid") != rid or
                type(reply.get("v")) is not int or reply["v"] != 1):
            raise ValueError
        if reply.get("type") == "STORED":
            mid = reply.get("mid")
            if reply.get("cid") != cid or not valid_id(mid):
                raise ValueError
            with db:
                updated = db.execute("""UPDATE pending SET state='stored',mid=?
                    WHERE account=? AND cid=? AND (mid IS NULL OR mid=?)""", (mid, account, cid, mid))
                if updated.rowcount != 1:
                    raise ValueError
            print(f"rid={rid} STORED cid={cid} mid={mid}")
            return
        code = reply.get("code")
        if (reply.get("type") != "ERROR" or code not in TRANSIENT | REJECTED
                or reply.get("retryable") is not (code in TRANSIENT)):
            raise ValueError
        print(f"rid={rid} ERROR {code}")
        if code in REJECTED or attempt == 6:
            return
        delay = min(5, 0.2 * 2**attempt * random.uniform(1, 1.25))
        if time.monotonic() + delay >= deadline:
            return
        time.sleep(delay)
