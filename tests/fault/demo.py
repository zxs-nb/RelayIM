"""两个回环应答进程。每个字节都由真实后端回报节点和 pid。"""
from contextlib import ExitStack
from pathlib import Path
import os
import socket
import subprocess
import sys

sys.path.insert(0, str(Path("deploy").resolve()))
from stream import proxy, connect


def backend(name):
    with socket.create_server(("127.0.0.1", 9101 if name == "A" else 9102)) as listener:
        identity = f"{name}:{os.getpid()}"
        print(identity, flush=True)
        while True:
            with listener.accept()[0] as peer:
                while peer.recv(1):
                    peer.sendall(identity.encode() + b"\n")


def expect(peer, identity):
    peer.sendall(b"?")
    actual = peer.makefile("rb").readline().strip()
    if actual != identity:
        raise RuntimeError("unexpected upstream")
    print(actual.decode(), flush=True)


def stop(child):
    child.terminate()
    child.wait(timeout=4)


def demo():
    with ExitStack() as stack:
        nodes = []
        for name in "AB":
            child = subprocess.Popen([sys.executable, "-B", __file__, name], stdout=subprocess.PIPE)
            stack.callback(stop, child)
            ident = child.stdout.readline().strip()
            if ident != f"{name}:{child.pid}".encode():
                raise RuntimeError("backend startup")
            nodes.append((child, ident))
        (a, first), (_, second) = nodes
        with proxy(), connect(9100) as old, connect(9100) as other:
            expect(old, first)
            expect(other, second)
            expect(old, first)
            stop(a)
            if old.recv(1):
                raise RuntimeError("old TCP survived")
            expect(other, second)
            other.close()
            with connect(9100) as new:
                expect(new, second)


if __name__ == "__main__":
    backend(sys.argv[1]) if len(sys.argv) > 1 else demo()
