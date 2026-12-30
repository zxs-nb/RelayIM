"""一条连接一个工作线程。同一进程内用单调时钟记录计划、首次发送、响应和整页提交。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from dataclasses import dataclass
import os
from pathlib import Path
import select
import sqlite3
import time
import uuid

from lab import require, wire
import inbox
import outbox

SECOND = 10**9
BODY = "x" * 128


@dataclass
class Window:
    warmup: int
    seconds: int
    drain: int

    def __post_init__(self):
        self.start = time.monotonic_ns() + self.warmup * SECOND + SECOND // 2
        self.end = self.seconds * SECOND
        self.deadline = self.end + self.drain * SECOND

    def now(self):
        return time.monotonic_ns() - self.start

    def wait(self, point):
        remaining = point - self.now()
        if remaining > 0:
            time.sleep(remaining / SECOND)


def produce(window, folder, sender, peer, target, bursts, sends):
    account = "sender:" + sender
    with closing(outbox.open_db(folder / sender)) as db:
        for slot in range(-window.warmup * bursts, window.seconds * bursts):
            planned = slot * SECOND // bursts
            window.wait(planned)
            if window.now() >= window.end:
                break
            cid = outbox.enqueue(db, account, target, BODY)
            rid = uuid.uuid4().hex
            frame = wire.encode(dict(v=1, type="SEND_DM", rid=rid, cid=cid, to=target, text=BODY))
            sent = window.now()
            if sent >= window.end:
                break
            row = dict(sender=sender, uid=target, cid=cid, planned_ns=planned, sent_ns=sent,
                       stored_ns=None, mid=None, error=None)
            sends.append(row)
            try:
                peer.sendall(frame)
                reply = wire.read_one(peer)
                received = window.now()
                if reply.get("type") == "ERROR" and reply.get("rid") == rid:
                    row["error"] = reply["code"] if reply.get("code") in outbox.TRANSIENT else "rejected"
                    continue
                mid = reply.get("mid")
                require(outbox.valid_id(mid) and reply == dict(v=1, type="STORED", rid=rid,
                                                               cid=cid, mid=mid), "STORED 错配")
                row.update(stored_ns=received, mid=mid)
                with db:
                    db.execute("UPDATE pending SET state='stored',mid=? WHERE account=? AND cid=?",
                               (mid, account, cid))
            except (OSError, EOFError, ValueError, RuntimeError) as exc:
                row["error"] = type(exc).__name__
                break


def consume(window, folder, uid, peer, pages, times):
    account = "receiver:" + uid
    with closing(outbox.open_db(folder / uid)) as db:
        receiver = inbox.Inbox(db, account)
        receiver.dirty = False
        # 提示触发额外的 SYNC，周期截止点独立于提示。每秒固定一次兜底。
        timer = -window.warmup * SECOND + SECOND // 8
        more = False
        while window.now() < window.deadline:
            if not (more or receiver.dirty):
                wait = max(0, min(timer, window.deadline) - window.now())
                if select.select([peer], [], [], wait / SECOND)[0]:
                    receiver.notice(wire.read_one(peer))
            now = window.now()
            if now >= window.deadline:
                break
            if now >= timer:
                source = "timer"
                timer += SECOND
            elif more:
                source = "more"
            elif receiver.dirty:
                source = "hint"
            else:
                continue
            receiver.dirty = False
            after = inbox.cursor(db, account)
            rid = uuid.uuid4().hex
            peer.sendall(wire.encode(dict(v=1, type="SYNC", rid=rid, after=str(after), limit=50)))
            reply = receiver.read_reply(peer, rid)
            inbox.apply(db, account, after, 50, reply)
            committed = window.now()
            for item in reply["items"]:
                key = (uid, item["mid"])
                require(key not in times, "重复落地")
                times[key] = committed
            pages.append(dict(uid=uid, start_ns=now, commit_ns=committed, source=source,
                              count=len(reply["items"])))
            more = reply["more"]


def read_local(folder, receivers):
    data = dict(heads={}, inbox=[])
    for uid in receivers:
        account = "receiver:" + uid
        with closing(sqlite3.connect((folder / uid).resolve().as_uri() + "?mode=ro", uri=True)) as db:
            data["heads"][uid] = inbox.cursor(db, account)
            for seq, mid in db.execute("SELECT seq,mid FROM received WHERE account=? ORDER BY seq",
                                       (account,)):
                data["inbox"].append((uid, seq, mid))
    return data


def resources(pid):
    proc = Path("/proc") / str(pid)
    fields = (proc / "stat").read_text().split()
    cpu = sum(map(int, fields[13:15])) / os.sysconf("SC_CLK_TCK")
    rss = int((proc / "statm").read_text().split()[1]) * os.sysconf("SC_PAGE_SIZE") / 1024**2
    return cpu, rss


def monitor(window, pids):
    window.wait(0)
    start = {name: resources(pid)[0] for name, pid in pids.items()}
    peak = dict.fromkeys(pids, 0)
    for second in range(1, window.seconds + 1):
        window.wait(second * SECOND)
        for name, pid in pids.items():
            _, rss = resources(pid)
            peak[name] = max(peak[name], rss)
    return {name: dict(cpu_pct=round((resources(pid)[0] - start[name]) * 100 / window.seconds, 2),
                       peak_rss_mib=round(peak[name], 2)) for name, pid in pids.items()}


def exercise(args, folder, senders, receivers, scenario, pids):
    targets = list(receivers)
    sends, pages, times = [], [], {}
    window = Window(args.warmup, args.seconds, args.drain)
    with ThreadPoolExecutor(max_workers=args.clients) as pool:
        jobs = {pool.submit(consume, window, folder, uid, peer, pages, times): uid
                for uid, peer in receivers.items()}
        for index, (sender, peer) in enumerate(senders.items()):
            target = targets[0] if scenario == "hot" else targets[index]
            job = pool.submit(produce, window, folder, sender, peer, target, args.bursts, sends)
            jobs[job] = sender
        usage = monitor(window, pids)
        # 即使一条连接失败也保留其余样本，并继续查库和核对落地。
        failures = {uid: type(job.exception()).__name__ for job, uid in jobs.items() if job.exception()}
    return sends, pages, times, usage, failures
