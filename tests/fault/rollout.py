"""附加实验。验证前台部署入口、已有 008 数据回退到 M09 二进制、原键重试。"""
from contextlib import ExitStack, contextmanager
from pathlib import Path
import os
import secrets
import select
import subprocess
import sys
import time
import uuid

from run import FRONT, PORTS, integration, verify_lab, wire, register, call, require
from replay import login_node

SCRIPT = ["bash", "deploy/m10.sh"]
SOCKET = Path("build/m10-lab/redis.sock").resolve()


@contextmanager
def component(name, previous=None):
    args = SCRIPT + [name]
    if previous:
        args = [previous, "--node", name, "--port", str(PORTS[name]), "--auth", "1",
                "--redis-socket", SOCKET]
    child = subprocess.Popen(args, stdout=subprocess.PIPE)
    try:
        if name == "redis":
            end = time.monotonic() + 5
            while not SOCKET.is_socket():
                require(time.monotonic() < end and child.poll() is None, "Redis startup")
                time.sleep(0.05)
        else:
            require(select.select([child.stdout], [], [], 8)[0], "startup timeout")
            line = child.stdout.readline()
            require(line.startswith(b"9101 PONG" if name == "proxy" else b"listening="), "startup")
        yield child
    finally:
        child.terminate()
        try:
            log = child.communicate(timeout=10)[0]
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
            raise
        require(child.returncode == 0, f"{name} exit")
        if name in PORTS:
            require(b"active=0 bytes=0" in log, f"{name} drain")


def rollout(previous):
    verify_lab()
    integration.observer = "build/release/dm_observe"
    require(previous.is_file() and not os.path.lexists(SOCKET), "check M09 binary and private socket")
    with component("redis"):
        for binary in (None, previous):
            with ExitStack() as stack:
                for name in PORTS:
                    stack.enter_context(component(name, binary))
                stack.enter_context(component("proxy"))
                subprocess.run(SCRIPT + ["status"], check=True, timeout=15)
                if not binary:
                    sender, uid = register(FRONT)
                    _, target = register(FRONT)
                    msg = dict(cid=str(uuid.uuid4()), to=target, text=secrets.token_hex(8))
                    integration.observe(uid, target, msg["cid"], 0, 0)
                with wire.connect(FRONT) as peer:
                    node = login_node(peer, sender, uid)
                    mid = call(peer, "SEND_DM", "STORED", **msg)
                    require(integration.observe(uid, target, msg["cid"], 1, 1) == mid, "SQL mismatch")
                    if not binary:
                        original = mid
                    require(mid == original, "rollback mid")
                    print(f"version={'M09' if binary else 'M10'} node={node} mid={mid} copies=1", flush=True)


if __name__ == "__main__":
    rollout(Path(sys.argv[1]))
