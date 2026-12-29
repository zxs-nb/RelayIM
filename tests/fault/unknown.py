"""F03。测试节点在写入 inbox 后停住，恢复时让实验库下一次回包随连接一起丢失。"""
import secrets
import select
import signal
import socketserver
import threading
import uuid

from cluster import call, register, require, wire
from integration import observe
from replay import stopped


class LabConnection(socketserver.BaseRequestHandler):
    def handle(self):
        with wire.connect(33340) as db:
            self.request.settimeout(4)
            while True:
                ready, _, _ = select.select([self.request, db], [], [], 5)
                if not ready:
                    continue
                for source in ready:
                    chunk = source.recv(65536)
                    if not chunk:
                        return
                    # 不解析或记录 TLS 数据。屏障触发后只保留请求方向。
                    if source is db and self.server.armed.is_set():
                        self.server.armed.clear()
                        self.server.lost.set()
                        return
                    (db if source is self.request else self.request).sendall(chunk)


def unknown(lab):
    cid = str(uuid.uuid4())
    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), LabConnection) as server:
        server.armed = threading.Event()
        server.lost = threading.Event()
        thread = threading.Thread(target=server.serve_forever, args=(0.05,))
        thread.start()
        try:
            a = lab.start("A", test=True, phase="before", cid=cid, db_port=str(server.server_address[1]))
            try:
                sender, uid = register(a.port)
                _, target = register(a.port)
                msg = dict(cid=cid, to=target, text=secrets.token_hex(8))
                observe(uid, target, cid, 0, 0)
                with wire.connect(a.port) as peer:
                    call(peer, "LOGIN", "LOGGED_IN", **sender)
                    rid = uuid.uuid4().hex
                    peer.sendall(wire.encode(dict(v=1, type="SEND_DM", rid=rid, **msg)))
                    stopped(a.proc)
                    server.armed.set()
                    a.proc.send_signal(signal.SIGCONT)
                    require(server.lost.wait(timeout=3), "no DB reply")
                    require(wire.read_one(peer) == dict(v=1, rid=rid, type="ERROR", code="UNKNOWN",
                                                        retryable=True), "commit was not unknown")
                    old = observe(uid, target, cid, 1, 1)
                    mid = call(peer, "SEND_DM", "STORED", **msg)
                    require(mid == old == observe(uid, target, cid, 1, 1), "unknown retry mismatch")
                    print(f"commit=UNKNOWN SQL=committed mid={old} retry={mid} copies=1")
            finally:
                a.close()
        finally:
            server.shutdown()
            thread.join()
