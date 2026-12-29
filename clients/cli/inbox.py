"""单连接串行补拉。每个实例只属于一次登录，提示不携带进度。"""
import random
import secrets
import sqlite3
import time

import outbox
import wire


class InvalidPage(ValueError):
    pass


def prepare(db):
    db.execute("""CREATE TABLE IF NOT EXISTS received(
        account TEXT NOT NULL, seq INTEGER NOT NULL, mid TEXT NOT NULL,
        sender TEXT NOT NULL, kind TEXT NOT NULL, target TEXT NOT NULL, body TEXT NOT NULL,
        PRIMARY KEY(account,seq), UNIQUE(account,mid))""")
    db.execute("""CREATE TABLE IF NOT EXISTS progress(
        account TEXT PRIMARY KEY NOT NULL, last_seq INTEGER NOT NULL)""")


def cursor(db, account):
    row = db.execute("SELECT last_seq FROM progress WHERE account=?", (account,)).fetchone()
    return row[0] if row else 0


def apply(db, account, after, limit, page):
    items = page.get("items")
    if (page.get("type") != "PAGE" or not isinstance(items, list) or len(items) > limit
            or type(page.get("more")) is not bool or (not items and page["more"])
            or page.get("next") != str(after + len(items))):
        raise InvalidPage
    with db:
        db.execute("BEGIN IMMEDIATE")
        saved = cursor(db, account)
        if after > saved:
            raise InvalidPage
        for seq, item in enumerate(items, after + 1):
            if (not isinstance(item, dict) or item.get("seq") != str(seq) or seq >= 2**63
                    or not all(outbox.valid_id(item.get(k)) for k in ("mid", "from", "target"))
                    or item.get("kind") not in ("dm", "group")
                    or (item["kind"] == "dm" and item["target"] != account.split(":")[1])
                    or (item["kind"] == "group" and item["from"] == account.split(":")[1])
                    or not isinstance(item.get("text"), str)
                    or not 1 <= len(item["text"].encode()) <= 4096):
                raise InvalidPage
            data = (item["mid"], item["from"], item["kind"], item["target"], item["text"])
            if seq <= saved:
                old = db.execute("""SELECT mid,sender,kind,target,body FROM received
                                    WHERE account=? AND seq=?""", (account, seq)).fetchone()
                if old != data:
                    raise InvalidPage
            else:
                try:
                    db.execute("INSERT INTO received VALUES(?,?,?,?,?,?,?)", (account, seq, *data))
                except sqlite3.IntegrityError as exc:
                    raise InvalidPage from exc
        end = after + len(items)
        if end > saved:
            db.execute("""INSERT INTO progress VALUES(?,?)
                          ON CONFLICT(account) DO UPDATE SET last_seq=excluded.last_seq""", (account, end))


class Inbox:
    def __init__(self, db, account, period=None):
        self.period = period
        self.db, self.account = db, account
        prepare(db)
        self.dirty = True
        self.deadline = 0
        self.failures = 0

    def notice(self, frame):
        if frame == {"v": 1, "type": "CHANGED"} and type(frame["v"]) is int:
            self.dirty = True
        elif not isinstance(frame, dict) or frame.get("type") != "PAGE":
            raise ValueError
        # 没有匹配在途 rid 的 PAGE 不能参与提交。

    def read_reply(self, sock, rid):
        while True:
            frame = wire.read_one(sock)
            if isinstance(frame, dict) and frame.get("rid") == rid:
                if type(frame.get("v")) is not int or frame["v"] != 1:
                    raise ValueError
                return frame
            self.notice(frame)

    def wait(self):
        if self.dirty and not self.failures:
            return 0
        return max(0, self.deadline - time.monotonic())

    def pull(self, sock, limit=20, verbose=False, source=None):
        if source is None:
            source = "hint" if self.dirty and not self.failures else "timer"
        while True:
            self.dirty = False
            after = cursor(self.db, self.account)
            rid = secrets.token_hex(8)
            sock.sendall(wire.encode(dict(v=1, type="SYNC", rid=rid, after=str(after), limit=limit)))
            reply = self.read_reply(sock, rid)
            try:
                if reply.get("type") == "ERROR":
                    if reply.get("code") not in outbox.TRANSIENT or reply.get("retryable") is not True:
                        raise ValueError
                    raise InvalidPage
                apply(self.db, self.account, after, limit, reply)
            except InvalidPage:
                self.failures += 1
                self.deadline = time.monotonic() + random.uniform(5, 6)
                warning = "同步失败" if self.failures == 1 else "持续同步失败，请检查收件箱"
                print(f"{warning} after={after}，保留原进度，稍后重试", flush=True)
                return
            self.failures = 0
            if verbose or reply["items"]:
                print(f"PAGE after={after} rows={len(reply['items'])} next={reply['next']}"
                      f" more={reply['more']} source={source}", flush=True)
            if not reply["more"] and not self.dirty:
                self.deadline = time.monotonic() + (self.period or random.uniform(5, 6))
                return
            source = "more" if reply["more"] else "hint"

    def summary(self):
        count, = self.db.execute("SELECT COUNT(*) FROM received WHERE account=?", (self.account,)).fetchone()
        return f"received={count} after={cursor(self.db, self.account)}"

    def history(self):
        for seq, mid, sender, kind, target in self.db.execute(
                "SELECT seq,mid,sender,kind,target FROM received WHERE account=? ORDER BY seq", (self.account,)):
            print(f"seq={seq} mid={mid} from={sender}" + (f" gid={target}" if kind == "group" else ""))
        print(self.summary())
