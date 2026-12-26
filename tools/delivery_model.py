"""Executable specification, deliberately sequential. No InnoDB or network emulation."""
from collections import defaultdict

class Store:
    def __init__(self):
        self.messages = {}
        self.inboxes = defaultdict(list)

    def commit(self, sender, cid, target, body, mid):
        key = (sender, cid)
        if key in self.messages:
            to, text, saved_id = self.messages[key]
            if (to, text) != (target, body):
                raise ValueError("IDEMPOTENCY_CONFLICT")
            return saved_id
        if any(x[2] == mid for x in self.messages.values()):
            raise ValueError("mid already assigned")
        rows = self.inboxes[target]
        self.messages[key] = (target, body, mid)
        rows.append((len(rows)+1, mid, body))
        return mid

    def page(self, target, after, limit=20):
        if not 1 <= limit <= 50 or after < 0:
            raise ValueError("bad cursor or limit")
        return self.inboxes[target][after:after+limit]

class Device:
    def __init__(self):
        self.rows = {}

    @property
    def cursor(self):
        return len(self.rows)

    def apply(self, page, crash=False):
        staged = dict(self.rows)
        for seq, mid, text in page:
            if seq in staged:
                if staged[seq] != (mid, text):
                    raise ValueError("seq remapped")
                continue
            if seq != len(staged)+1 or any(x[0] == mid for x in staged.values()):
                raise ValueError("gap or duplicate mid")
            staged[seq] = (mid, text)
            if crash:
                raise InterruptedError("before local commit")
        self.rows = staged

def run():
    db, dev = Store(), Device()
    db.commit("C","k2","B","second allocated",42)
    first = db.page("B",0)
    dev.apply(first)
    db.commit("A","k1","B","first allocated",41)
    wrong = [mid for _,mid,_ in db.page("B",0) if mid > 42]
    print("mid > 42:",wrong,"漏读 41")
    dev.apply(db.page("B",dev.cursor))
    print("seq 顺序:",[x[0] for x in dev.rows.values()])
    retry = db.commit("A","k1","B","first allocated",43)
    dev.apply(db.page("B",0))
    print("重试返回",retry,"两条不同消息，共",dev.cursor,"条本地记录")
    if wrong or retry!=41 or [x[0] for x in dev.rows.values()] != [42,41]:
        raise RuntimeError("model mismatch")

if __name__ == "__main__":
    run()
