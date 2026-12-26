"""Protocol v1 probe. Only connects to the local test port when explicitly requested."""
import argparse
import json
import socket
import struct

def encode(value):
    data = json.dumps(value, ensure_ascii=False, separators=(",",":")).encode("utf8")
    if not 1 <= len(data) <= 65536:
        raise ValueError("invalid frame size")
    return struct.pack("!I",len(data))+data

def exact(sock,n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n-len(buf))
        if not chunk:
            raise EOFError("truncated frame")
        buf.extend(chunk)
    return bytes(buf)

def read_one(sock):
    n, = struct.unpack("!I",exact(sock,4))
    if not 1 <= n <= 65536:
        raise ValueError("invalid frame size")
    return json.loads(exact(sock,n).decode("utf8"))

def connect(port):
    return socket.create_connection(("127.0.0.1",port),timeout=4)

def probe(port):
    a,b = (encode(dict(v=1,type="PING",rid=r)) for r in ("p1","p2"))
    with connect(port) as sock:
        for part in (a[:1],a[1:3],a[3:7],a[7:]+b):
            sock.sendall(part)
        for rid in ("p1","p2"):
            obj=read_one(sock)
            if obj != dict(v=1,type="PONG",rid=rid):
                raise RuntimeError("PONG mismatch")
    for n in (0,65537,0xffffffff):
        with connect(port) as sock:
            sock.sendall(struct.pack("!I",n))
            try:
                if sock.recv(1):
                    raise RuntimeError("expected close on bad length")
            except ConnectionResetError:
                pass
    print("PASS: two ordered PONGs and three rejected lengths")

def selftest():
    x={"v":1,"type":"PING","rid":"p1"}
    a=encode(x)
    s,t = socket.socketpair()
    with s,t:
        s.sendall(a[:1])
        s.sendall(a[1:]+a)
        if read_one(t)!=x or read_one(t)!=x:
            raise RuntimeError("frame mismatch")
    print("PASS: local wire self-test (no server)")

if __name__ == "__main__":
    p=argparse.ArgumentParser()
    group=p.add_mutually_exclusive_group(required=True)
    group.add_argument("--self-test",action="store_true")
    group.add_argument("--port",type=int)
    args=p.parse_args()
    if args.self_test:
        selftest()
    else:
        probe(args.port)
