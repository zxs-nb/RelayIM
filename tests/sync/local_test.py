"""半页强制退出，重开同一文件后核验事务原子性和映射一致性。"""
from contextlib import closing
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("clients/cli").resolve()))
import main
import inbox
import outbox


def check(ok):
    if not ok:
        raise RuntimeError("local recovery assertion")


def item(n):
    return {"seq": str(n), "mid": str(100-n), "from": "1", "kind": "dm", "target": "2",
            "text": "\x00界 "}


def page(*numbers):
    return dict(v=1, type="PAGE", rid="r", next=str(numbers[-1]), more=False,
                items=[item(n) for n in numbers])


def rows(db):
    return db.execute("SELECT seq,mid FROM received ORDER BY seq").fetchall()


account = "bob:2"
if len(sys.argv) == 2:
    with closing(outbox.open_db(Path(sys.argv[1]))) as db:
        # SQLite 执行第二条写之前，第一条只在本事务内可见。
        db.create_function("die", 0, lambda: os._exit(42))
        db.execute("""CREATE TEMP TRIGGER half BEFORE INSERT ON received
                      WHEN NEW.seq=3 AND (SELECT count(*) FROM received)=2
                      BEGIN SELECT die(); END""")
        inbox.apply(db, account, 1, 20, page(2, 3))
        raise RuntimeError("crash not reached")

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "local.sqlite3"
    with closing(outbox.open_db(path)) as db:
        inbox.prepare(db)
        inbox.apply(db, account, 0, 20, page(1))
    check(subprocess.run([sys.executable, "-B", __file__, str(path)], timeout=6).returncode == 42)
    with closing(outbox.open_db(path)) as db:
        check(inbox.cursor(db, account) == 1 and rows(db) == [(1, "99")])
        for bad in [page(2, 4), dict(page(2, 3), next="4"), dict(page(2), items=[], more=True),
                    dict(page(2), more=1), dict(page(2), next=2), page(2, 3, 4)] + [
                dict(page(2, 3), items=[item(2), dict(item(3), **fields)])
                for fields in (dict(mid="99"), dict(mid="98"), dict(seq="03"), dict(target="1"),
                               dict(text=""), dict(text="界"*1400), dict(kind="bad"), {"from": "0"})]:
            try:
                inbox.apply(db, account, 1, 2, bad)
                raise RuntimeError("bad page accepted")
            except inbox.InvalidPage:
                check(inbox.cursor(db, account) == 1 and rows(db) == [(1, "99")])
        inbox.apply(db, account, 1, 20, page(2, 3))
        inbox.apply(db, account, 0, 20, page(1, 2))
        for change in (dict(mid="1"), dict(text="x"), {"from": "7"}):
            try:
                inbox.apply(db, account, 0, 20, dict(page(1), items=[dict(item(1), **change)]))
                raise RuntimeError("remap accepted")
            except inbox.InvalidPage:
                check(inbox.cursor(db, account) == 3 and len(rows(db)) == 3)
        check(inbox.cursor(db, "alice:1") == 0)
        check(rows(db) == [(1, "99"), (2, "98"), (3, "97")])
        print("half-exit=42 restart=1 replay=3 rollback=OK mapping=OK")
