"""用独立 M11 Compose 主库、两个 Release 节点和临时客户端进行私聊对照。"""
import argparse
from contextlib import ExitStack
import fcntl
import json
import os
from pathlib import Path
import subprocess
import tempfile

from lab import Redis, login, node, require, snapshot, verify_lab
from load import exercise, read_local
from results import reconcile, summary


def run_case(args, scenario, hints, path):
    print(f"running {path}", flush=True)
    binary = verify_lab(args.build)
    stats = {}
    config = dict(vars(args), build=str(args.build), binary=binary, scenario=scenario, hints=hints)
    with tempfile.TemporaryDirectory(dir="build") as temp, ExitStack() as stack:
        folder = Path(temp)
        redis = Redis(folder) if hints == "on" else None
        if redis:
            stack.callback(redis.stop)
            redis.start()
        a, pid_a = stack.enter_context(node(args.build / binary, "A", redis, stats))
        b, pid_b = stack.enter_context(node(args.build / binary, "B", redis, stats))
        if redis:
            redis.ready()
        count = args.clients // 2
        senders = dict(login(stack, a, "A") for _ in range(count))
        receivers = dict(login(stack, b, "B") for _ in range(count))
        require(len(set(senders) | set(receivers)) == args.clients, "注册账号重复")
        before = snapshot(args.build, senders, receivers)
        require(not before["messages"] and not before["inbox"] and not any(before["heads"].values()),
                "初始库非空")
        sends, pages, times, usage, failures = exercise(
            args, folder, senders, receivers, scenario, dict(A=pid_a, B=pid_b, client=os.getpid()))
        local = read_local(folder, receivers)
        sql = snapshot(args.build, senders, receivers)
        checks = reconcile(sends, sql, local, times)
        locks = {k: value - before["status"][k] for k, value in sql["status"].items()}
        metrics = summary(sends, pages, count * args.bursts * args.seconds, args.seconds)
        raw = dict(config=config, before=before, sends=sends, pages=pages, sql=sql, local=local,
                   failures=failures)
        path.with_suffix(".json").write_text(json.dumps(raw) + "\n")

    report = dict(config=config, ports=[a, b], checks=checks, metrics=metrics, locks=locks, failures=failures,
                  processes=usage, nodes=stats)
    path.with_suffix(".summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report), flush=True)
    require(not failures and not checks["issues"], "连接异常或投递核验失败")
    if binary == "bench_server":
        require(all(node_stats.get("pool_count", 0) > 0 for node_stats in stats.values()), "缺少池指标")
    require(len(sends) == count * args.bursts * (args.warmup + args.seconds)
            and all(s["stored_ns"] is not None for s in sends), "存在未发或未确认请求")
    require(metrics["unique"] == metrics["planned"] and not metrics["unfinished"], "采样未收齐")
    if hints == "on":
        require(stats["B"]["received"] and any(p["source"] == "hint" for p in pages), "未观察到跨节点提示")
    else:
        require(not any(p["source"] == "hint" for p in pages), "关闭提示时收到 CHANGED")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    parser.add_argument("--scenario", choices=("uniform", "hot", "matrix"), default="uniform")
    parser.add_argument("--hints", choices=("off", "on"), default="on")
    parser.add_argument("--clients", type=int, default=20, help="一半固定在 A 发送，一半在 B 接收")
    parser.add_argument("--bursts", type=int, default=4, help="每秒计划批数，每批每名发送者各一条")
    parser.add_argument("--warmup", type=int, default=20)
    parser.add_argument("--seconds", type=int, default=90)
    parser.add_argument("--drain", type=int, default=30)
    args = parser.parse_args()
    if not 2 <= args.clients <= 200 or args.clients % 2:
        parser.error("clients 需为 2 到 200 之间的偶数")
    if min(args.warmup, args.seconds, args.bursts, args.drain) < 1:
        parser.error("预热、采样、排空时间及每秒批数必须为正整数")
    if args.scenario == "matrix" and args.clients < 4:
        parser.error("对照实验至少需要两位收件人")
    verify_lab(args.build)
    with Path("build/m11-lab/bench.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        root = Path("artifacts/M11")
        root.mkdir(parents=True, exist_ok=True)
        output = Path(tempfile.mkdtemp(prefix="run-", dir=root))
        head = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
        (output / "HEAD").write_text(head + "\n")
        print("output", output, "HEAD", head, flush=True)
        if args.scenario == "matrix":
            # 轮换次序，均匀开启提示的同一轮数据同时用作两组比较的参照。
            cases = [("uniform", "off"), ("uniform", "on"), ("hot", "on")]
            for i in range(3):
                for scenario, hints in cases[i:] + cases[:i]:
                    run_case(args, scenario, hints, output / f"r{i+1}-{scenario}-{hints}")
        else:
            run_case(args, args.scenario, args.hints, output / f"r1-{args.scenario}-{args.hints}")


if __name__ == "__main__":
    main()
