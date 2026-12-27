"""可选 Linux 回环实验。内核套接字缓冲大小影响触发点，确定性断言见 session_tests。"""
from pathlib import Path
import socket
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import wire


def run(server):
    with subprocess.Popen([server, "--port", "0", "--threads", "4", "--session-bytes", "4096"],
                          stdout=subprocess.PIPE, text=True) as node:
        try:
            ready = node.stdout.readline().strip()
            print(ready)
            port = int(ready.split()[0].split(":")[1])
            with socket.socket() as peer:
                peer.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
                peer.settimeout(12)
                peer.connect(("127.0.0.1", port))
                # 最多 128 批，不读取回包。每个 rid 恰好 64 字节。
                try:
                    for i in range(128):
                        peer.sendall(b"".join(
                            wire.encode(dict(v=1, type="PING", rid=f"{j:064d}"))
                            for j in range(i * 1024, (i + 1) * 1024)))
                except (ConnectionResetError, BrokenPipeError):
                    print("slow peer closed")
                wire.probe(port)
        finally:
            node.terminate()
            try:
                summary, _ = node.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                node.kill()
                node.wait()
                raise
            print(summary.strip())
        if node.returncode or "overloads=1 active=0 bytes=0" not in summary:
            raise RuntimeError("expected one overload and complete cleanup")


if __name__ == "__main__":
    run(sys.argv[1])
