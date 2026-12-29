"""群发 pending 和混合收件箱不依赖服务端即可复现。"""
from contextlib import closing
from pathlib import Path
import sqlite3
import sys
import tempfile

sys.path.insert(0, str(Path("clients/cli").resolve()))
import main
import inbox
import outbox

account = "bob:7"
with closing(sqlite3.connect(":memory:")) as db:
    inbox.prepare(db)
    dm = dict(seq="1", mid="3", kind="dm", target="7", text="x", **{"from": "2"})
    group = dict(dm, seq="2", mid="4", kind="group", target="8")
    page = dict(type="PAGE", next="2", more=False, items=[dm, group])
    inbox.apply(db, account, 0, 2, page)
    inbox.apply(db, account, 0, 2, page)
    for change in (dict(target="0"), dict(target="9"), dict(kind="dm"), {"from": "7"}):
        try:
            inbox.apply(db, account, 0, 2, dict(page, items=[dm, dict(group, **change)]))
            raise RuntimeError("accepted bad page")
        except inbox.InvalidPage:
            pass
    if inbox.cursor(db, account) != 2:
        raise RuntimeError("cursor")
    print("mixed replay OK")


class Dropped:
    def sendall(self, data):
        self.data = data
        msg = main.wire.read_one(self)
        with closing(sqlite3.connect(path)) as observer:
            row = observer.execute("SELECT account,cid,kind,target,body,state,mid FROM pending").fetchone()
        if (row != (account, cid, "group", "8", body, "pending", None)
                or msg != dict(type="SEND_GROUP", gid="8", text=body, cid=cid, v=1, rid=msg["rid"])):
            raise RuntimeError("wire or pending")
        raise EOFError

    def recv(self, n):
        data, self.data = self.data[:n], self.data[n:]
        return data


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "group.sqlite3"
    body = "界\0 "
    with closing(outbox.open_db(path)) as db:
        cid = outbox.enqueue(db, account, "8", body, "group")
        try:
            outbox.send(Dropped(), db, account, cid)
            raise RuntimeError("missing drop")
        except EOFError:
            pass
    with closing(outbox.open_db(path)) as db:
        if outbox.pending(db, account) != [cid] or outbox.pending(db, "alice:1"):
            raise RuntimeError("lost key or wrong account")
    print("group pending-before-send restart OK")
