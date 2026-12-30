"""M11 双节点实验栈。只启动本轮子进程，主库由项目 Compose 单独管理。"""
from contextlib import contextmanager
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import uuid

sys.path.insert(0, str(Path("tests/cluster").resolve()))
from cluster import Redis, register, require, wire


def verify_lab(build):
    config = (build / "CMakeCache.txt").read_text().splitlines()
    require("CMAKE_BUILD_TYPE:STRING=Release" in config and "RELAYIM_SANITIZER:STRING=none" in config,
            "请使用无 sanitizer 的 Release 构建")
    expected = dict(RELAYIM_DB_PORT="33341", RELAYIM_LAB_DIR="m11-lab",
                    RELAYIM_DB_PASSWORD_FILE=str(Path("build/m11-lab/db-password").absolute()))
    require(all(os.environ.get(key) == value for key, value in expected.items()), "M11 环境不匹配")
    address = subprocess.check_output(["docker", "compose", "-p", "relayim_m11", "-f",
                                       "deploy/lab.yml", "port", "mysql", "3306"], text=True, timeout=10)
    require(address.strip() == "127.0.0.1:33341", "M11 主库端口不匹配")
    return "bench_server" if "RELAYIM_TEST_BENCH:BOOL=ON" in config else "relay-server"


@contextmanager
def node(binary, name, redis, stats):
    args = [binary, "--auth", "1", "--port", "0", "--threads", "4", "--node", name]
    if redis:
        args.extend(["--redis-socket", redis.path])
    proc = subprocess.Popen(args, stdout=subprocess.PIPE, text=True)
    try:
        require(select.select([proc.stdout], [], [], 10)[0], "启动超时")
        match = re.fullmatch(r"listening=127\.0\.0\.1:(\d+) threads=4\n", proc.stdout.readline())
        require(match, "节点启动失败")
        yield int(match[1]), proc.pid
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            log = proc.communicate(timeout=10)[0]
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        stats[name] = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", log)}
        require(proc.returncode == 0 and "active=0 bytes=0" in log, "排空失败")


def login(stack, port, name):
    creds, uid = register(port)
    peer = stack.enter_context(wire.connect(port))
    rid = uuid.uuid4().hex
    peer.sendall(wire.encode(dict(v=1, rid=rid, type="LOGIN", **creds)))
    require(wire.read_one(peer) == dict(v=1, rid=rid, type="LOGGED_IN", uid=uid, node=name),
            "账号或登录节点错误")
    return uid, peer


def snapshot(build, senders, receivers):
    lines = subprocess.check_output([build / "bench_observe", *senders, *receivers],
                                    text=True, timeout=30).splitlines()
    data = dict(messages=[], inbox=[], heads={}, status={})
    for line in lines:
        kind, *fields = line.split()
        if kind == "message":
            data["messages"].append(tuple(fields))
        elif kind == "head":
            data["heads"][fields[0]] = int(fields[1])
        elif kind == "inbox":
            uid, seq, mid = fields
            data["inbox"].append((uid, int(seq), mid))
        elif kind == "status":
            data["status"][fields[0]] = int(fields[1])
        else:
            raise RuntimeError("观察器输出格式错误")
    require(data["heads"].keys() == receivers.keys(), "缺少头行")
    require(len(data["status"]) == 2, "缺少锁计数")
    return data
