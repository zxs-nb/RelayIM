"""独立 Nginx 前台进程及 v1 回环探活。从仓库根执行。"""
from contextlib import contextmanager
from pathlib import Path
import argparse
import secrets
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path("tools").resolve()))
from wire import connect, encode, read_one


def ping(port):
    rid = secrets.token_hex(8)
    with connect(port) as sock:
        sock.sendall(encode(dict(v=1, rid=rid, type="PING")))
        if read_one(sock) != dict(v=1, rid=rid, type="PONG"):
            raise RuntimeError(f"probe failed port={port}")


@contextmanager
def proxy():
    with tempfile.TemporaryDirectory(dir="build") as prefix:
        args = ["/usr/sbin/nginx", "-e", "stderr", "-p", str(Path(prefix).resolve()),
                "-c", str(Path("deploy/nginx.conf").resolve())]
        subprocess.run(args + ["-t"], check=True, timeout=5)
        proc = subprocess.Popen(args)
        try:
            pid = Path(prefix) / "nginx.pid"
            deadline = time.monotonic() + 5
            while not pid.exists() or pid.read_text().strip() != str(proc.pid):
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("nginx startup")
                time.sleep(0.02)
            yield proc
        finally:
            if proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
        if proc.returncode:
            raise RuntimeError("nginx exit")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("serve", "health"))
    options = parser.parse_args()
    for port in (9101, 9102):
        ping(port)
        print(f"{port} PONG")
    if options.action == "serve":
        import signal
        with proxy() as child:
            ping(9100)
            print("9100 PONG", flush=True)
            signal.signal(signal.SIGTERM, lambda *_: child.terminate())
            try:
                child.wait()
            except KeyboardInterrupt:
                pass
    else:
        ping(9100)
        print("9100 PONG")
