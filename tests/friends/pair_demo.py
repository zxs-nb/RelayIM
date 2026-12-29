"""最小实验，只用内存表检查无向键与双向读取。"""
import sqlite3


def key(a, b):
    return min(a, b), max(a, b)


with sqlite3.connect(":memory:") as db:
    db.execute("CREATE TABLE pairs(lo INTEGER, hi INTEGER, PRIMARY KEY(lo,hi), CHECK(lo<hi))")
    db.execute("CREATE INDEX reverse_pair ON pairs(hi,lo)")
    db.executemany("INSERT INTO pairs VALUES (?,?)", [key(7, 2), key(11, 7), key(1, 3)])
    try:
        db.execute("INSERT INTO pairs VALUES (?,?)", key(2, 7))
    except sqlite3.IntegrityError:
        print("reverse=duplicate")
    else:
        raise RuntimeError("reverse request created a second row")
    for after, expected in [(0, [2, 11]), (2, [11]), (11, [])]:
        rows = db.execute("""SELECT hi AS peer FROM pairs WHERE lo=? AND hi>?
                             UNION ALL SELECT lo FROM pairs WHERE hi=? AND lo>?
                             ORDER BY peer LIMIT ?""", (7, after, 7, after, 3))
        peers = [peer for peer, in rows]
        if peers != expected:
            raise RuntimeError("wrong page")
        print(f"uid=7 after={after} peers={peers}")
