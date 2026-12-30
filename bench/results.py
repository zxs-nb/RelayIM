"""按发送键和投递键核对整轮数据。时间点均来自同一进程的 monotonic_ns。"""
from collections import Counter, defaultdict


def distribution(samples):
    values = sorted(samples)
    count = len(values)
    result = {"n": count}
    for p, minimum in ((50, 1), (95, 20), (99, 100)):
        rank = (count * p + 99) // 100
        result[f"p{p}_ms"] = round(values[rank - 1] / 1e6, 4) if count >= minimum else None
    return result


def check_inbox(name, snapshot, expected, issues):
    deliveries = set()
    sequences = defaultdict(list)
    for uid, seq, mid in snapshot["inbox"]:
        deliveries.add((uid, mid))
        sequences[uid].append(seq)
    issues[name + "_duplicate"] = len(snapshot["inbox"]) - len(deliveries)
    issues[name + "_missing"] = len(expected - deliveries)
    issues[name + "_extra"] = len(deliveries - expected)
    for uid, head in snapshot["heads"].items():
        numbers = sequences.pop(uid, [])
        if len(numbers) != head or sorted(numbers) != list(range(1, len(numbers) + 1)):
            issues[name + "_gap"] += 1
    issues[name + "_no_head"] = len(sequences)


def reconcile(sends, sql, local, times):
    issues = Counter()
    messages = {(sender, cid): (uid, mid) for sender, cid, uid, mid in sql["messages"]}
    keys = {(s["sender"], s["cid"]) for s in sends}
    issues["duplicate_key"] = len(sends) - len(keys) + len(sql["messages"]) - len(messages)
    issues["unexpected_key"] = len(messages.keys() - keys)
    issues["head_mismatch"] = len(sql["heads"].items() ^ local["heads"].items())
    unknown_committed = 0
    expected = set()
    for sample in sends:
        sample["landed_ns"] = None
        result = messages.get((sample["sender"], sample["cid"]))
        if sample["stored_ns"] is not None and result != (sample["uid"], sample["mid"]):
            issues["ack_mismatch"] += 1
        if result is None:
            continue
        uid, mid = result
        sample["sql_mid"] = mid
        if sample["stored_ns"] is None:
            unknown_committed += 1
        if uid != sample["uid"]:
            issues["wrong_target"] += 1
        key = (sample["uid"], mid)
        expected.add(key)
        sample["landed_ns"] = times.get(key)
        if sample["landed_ns"] is None or sample["landed_ns"] < sample["sent_ns"]:
            issues["invalid_landing"] += 1
    issues["duplicate_mid"] = len(messages) - len({mid for uid, mid in messages.values()})
    issues["unexpected_landing"] = len(times.keys() - expected)
    check_inbox("sql", sql, expected, issues)
    check_inbox("local", local, expected, issues)
    issues["seq_mismatch"] = len(set(sql["inbox"]) ^ set(local["inbox"]))
    return dict(messages=len(sql["messages"]), expected=len(expected), sql=len(sql["inbox"]),
                local=len(local["inbox"]), unknown_committed=unknown_committed, issues=dict(+issues))


def summary(sends, pages, planned, seconds):
    # 按预定发送窗口选取同一批消息，包括排空期才收到的确认与落地。
    rows = [s for s in sends if s["planned_ns"] >= 0]
    queries = [p for p in pages if 0 <= p["start_ns"] < seconds * 10**9]
    intervals = [(s["sent_ns"], 1) for s in rows]
    intervals.extend((s["stored_ns"], -1) for s in rows if s["stored_ns"] is not None)
    peak = pending = 0
    for _, change in sorted(intervals):
        pending += change
        peak = max(peak, pending)
    errors = Counter(s["error"] for s in rows if s["error"])
    unique = len({s["sql_mid"] for s in rows if "sql_mid" in s})
    empty = sum(p["count"] == 0 for p in queries)
    return dict(planned=planned, sent=len(rows), unsent=planned - len(rows),
                errors=dict(errors), error_ratio=sum(errors.values()) / len(rows) if rows else None,
                unfinished=sum(s["stored_ns"] is None or s["landed_ns"] is None for s in rows),
                unique=unique, unique_per_sec=unique / seconds,
                queries=len(queries), empty_per_sec=empty / seconds, pending_peak=peak,
                sources=dict(Counter(p["source"] for p in queries)),
                send_lag=distribution(s["sent_ns"] - s["planned_ns"] for s in rows),
                stored=distribution(s["stored_ns"] - s["sent_ns"] for s in rows
                                    if s["stored_ns"] is not None),
                landed=distribution(s["landed_ns"] - s["sent_ns"] for s in rows
                                    if s["landed_ns"] is not None))
