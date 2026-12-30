"""用模拟协议帧和真实 SQLite 提交验证两类延迟样本的时间边界。"""

from contextlib import closing
import io
import json
from pathlib import Path
import sqlite3
from statistics import median
import sys
from tempfile import TemporaryDirectory
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "clients/cli"), str(ROOT / "tools")]
import inbox
import outbox
import wire

ACCOUNT = "receiver:2"
DELAY_MS = 80


class FrameStream(io.BytesIO):
    recv = io.BytesIO.read


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def local_rows(db):
    return db.execute("SELECT seq, mid FROM received WHERE account=? ORDER BY seq",
                      (ACCOUNT,)).fetchall()


def observe(path, mid, delay_ms=0, bad_page=False):
    cid = str(uuid.uuid4())
    body = "x" * 128
    send = dict(v=1, type="SEND_DM", rid="send", cid=cid, to="2", text=body)
    stored = dict(v=1, type="STORED", rid=send["rid"], cid=cid, mid=mid)
    item = dict(seq="1", mid=mid, kind="dm", target="2", text=body, **{"from": "1"})
    items = [item]
    if bad_page:
        items.append(dict(item, seq="3", mid=str(int(mid) + 1)))
    page = dict(v=1, type="PAGE", rid="pull", items=items, next=str(len(items)), more=False)

    with closing(outbox.open_db(path)) as db, closing(sqlite3.connect(path)) as reader:
        inbox.prepare(db)
        request = wire.encode(send)
        sent_ns = time.monotonic_ns()
        require(wire.read_one(FrameStream(request)) == send, "发送夹具未收到预期 SEND_DM")
        reply = wire.read_one(FrameStream(wire.encode(stored)))
        stored_ns = time.monotonic_ns()
        require(reply == stored and outbox.valid_id(reply["mid"]), "STORED 与发送键不匹配")
        require(not local_rows(reader) and inbox.cursor(reader, ACCOUNT) == 0,
                "收到 STORED 时本地应仍为空")

        reply = wire.read_one(FrameStream(wire.encode(page)))
        page_ns = time.monotonic_ns()
        require(reply == page, "接收夹具未收到预期 PAGE")
        require(not local_rows(reader) and inbox.cursor(reader, ACCOUNT) == 0,
                "解码 PAGE 时本地应仍为空")
        if delay_ms:
            time.sleep(delay_ms / 1000)

        changes_before = db.total_changes
        landed_ns = None
        try:
            inbox.apply(db, ACCOUNT, 0, 20, reply)
        except inbox.InvalidPage:
            require(bad_page, "有效页被拒绝")
            require(db.total_changes == changes_before + 1, "失败页未执行第一行插入")
            require(not local_rows(reader) and inbox.cursor(reader, ACCOUNT) == 0,
                    "跳号页回滚后本地存在残留或游标前进")
        else:
            landed_ns = time.monotonic_ns()
            require(not bad_page, "跳号页被提交")
            require(local_rows(reader) == [(1, stored["mid"])] and inbox.cursor(reader, ACCOUNT) == 1,
                    "独立连接读到的已提交记录或游标不匹配")
            require(landed_ns > page_ns >= stored_ns >= sent_ns, "计时点次序与夹具不符")
            require(landed_ns - page_ns >= delay_ms * 1_000_000, "落地计时未覆盖夹具等待")

    return dict(cid=cid, mid=stored["mid"], uid="2", delay_ms=delay_ms,
                rejected=bad_page, stored_ns=stored_ns - sent_ns, page_ns=page_ns - sent_ns,
                landed_ns=None if landed_ns is None else landed_ns - sent_ns)


def summarize(rows, endpoint):
    values = [row[endpoint] for row in rows if row[endpoint] is not None]
    return dict(samples=len(values), missing=len(rows) - len(values),
                p50_ns=median(values) if values else None)


def main():
    with TemporaryDirectory(prefix="relayim-m11-") as folder:
        root = Path(folder)
        groups = {
            "normal": [observe(root / f"{n}.sqlite3", str(n)) for n in range(41, 44)],
            "delay": [observe(root / f"{n}.sqlite3", str(n), delay_ms=DELAY_MS) for n in range(44, 47)],
            "rollback": [observe(root / "47.sqlite3", "47", bad_page=True)],
        }
    for case, rows in groups.items():
        stored = summarize(rows, "stored_ns")
        landed = summarize(rows, "landed_ns")
        require(stored["missing"] == 0, "STORED 样本缺失")
        require(landed["missing"] == (1 if case == "rollback" else 0), "落地样本数错误")
        print(json.dumps(dict(case=case, stored=stored, landed=landed, rows=rows)))


if __name__ == "__main__":
    main()
