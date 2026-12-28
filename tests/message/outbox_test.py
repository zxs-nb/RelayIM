"""第二连接在 sendall 入口检查落盘结果，并模拟丢包、错误回包和重试。"""
from contextlib import closing
from pathlib import Path
import sqlite3
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path("clients/cli").resolve()))
import main
import outbox
import wire


def require(ok):
    if not ok:
        raise RuntimeError("outbox assertion")


class Socket:
    def __init__(self, path, body):
        self.path = path
        self.body = body
        self.seen = set()
        self.answers = iter(["lost", "cid", "rid", "mid", "BUSY", "UNKNOWN", "ok", "changed",
                             "IDEMPOTENCY_CONFLICT"])

    def sendall(self, data):
        self.data = data
        msg = wire.read_one(self)
        require(msg["type"] == "SEND_DM" and msg["rid"] not in self.seen)
        self.seen.add(msg["rid"])
        with closing(sqlite3.connect(self.path)) as db:
            row = db.execute("SELECT cid,target,body,state,mid FROM pending").fetchone()
        require(row[:3] == (msg["cid"], msg["to"], self.body) and msg["text"] == self.body)
        reply = dict(v=1, type="STORED", rid=msg["rid"], cid=msg["cid"], mid="42")
        mode = next(self.answers)
        if mode == "lost":
            require(row[3:] == ("pending", None))
            raise EOFError
        if mode in ("cid", "rid", "mid"):
            reply[mode] = "0"
        elif mode == "changed":
            reply["mid"] = "43"
        elif mode != "ok":
            reply = dict(v=1, type="ERROR", rid=msg["rid"], code=mode,
                         retryable=mode != "IDEMPOTENCY_CONFLICT")
        self.data = wire.encode(reply)

    def recv(self, n):
        part, self.data = self.data[:n], self.data[n:]
        return part


with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "case.sqlite3"
    body = " " + chr(0) + "界" + " " * 4091
    sock = Socket(path, body)
    account = "alice:1"
    with closing(outbox.open_db(path)) as db:
        cid = outbox.enqueue(db, account, "2", body)
        try:
            outbox.send(sock, db, account, cid)
            raise RuntimeError("lost reply")
        except EOFError:
            pass
    with closing(outbox.open_db(path)) as db:
        require(outbox.pending(db, account) == [cid] and not outbox.pending(db, "bob:2"))
        outbox.send(sock, db, "bob:2", cid)
        require(len(sock.seen) == 1)
        for _ in range(3):
            try:
                outbox.send(sock, db, account, cid)
                raise RuntimeError("invalid reply accepted")
            except ValueError:
                require(outbox.pending(db, account) == [cid])
        with patch("time.sleep") as delay:
            outbox.send(sock, db, account, cid)
            require(delay.call_count == 2)
        require(not outbox.pending(db, account))
        try:
            outbox.send(sock, db, account, cid)
            raise RuntimeError("mid remapped")
        except ValueError:
            pass
        outbox.send(sock, db, account, cid)
        require(db.execute("SELECT body,state,mid FROM pending").fetchall() == [(body, "stored", "42")])
        require(len(sock.seen) == 9)
    print("pending-before-send restart account rid cid mid backoff conflict OK")
