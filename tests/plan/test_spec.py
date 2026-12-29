import subprocess
import sys
import json
import unittest
import struct
import socket
from pathlib import Path
root = Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/"tools"))
from check_plan import markdown_links
from delivery_model import Store, Device
from wire import encode, read_one

class Delivery(unittest.TestCase):
    def setUp(self):
        self.db,self.dev = Store(),Device()

    def test_reversed_commit(self):
        self.db.commit("a","2","b","late id",42)
        self.dev.apply(self.db.page("b",0))
        self.db.commit("c","1","b","early id",41)
        self.assertEqual([m for _,m,_ in self.db.page("b",0) if m>42],[])
        self.dev.apply(self.db.page("b",self.dev.cursor))
        self.assertEqual([m for m,_ in self.dev.rows.values()],[42,41])

    def test_retry(self):
        for i in range(20):
            self.assertEqual(self.db.commit("a","k","b","x",i+1),1)
        self.assertEqual(len(self.db.page("b",0)),1)

    def test_conflict(self):
        self.db.commit("a","k","b","x",1)
        for target,body in (("c","x"),("b","y")):
            with self.assertRaisesRegex(ValueError,"CONFLICT"):
                self.db.commit("a","k",target,body,2)
        self.assertEqual(self.db.page("c",0),[])

    def test_sender_scope(self):
        for i,s in enumerate(("a","b")):
            self.db.commit(s,"k","c","x",i+1)
        self.assertEqual(len(self.db.page("c",0)),2)

    def test_crash(self):
        page=[(1,5,"x"),(2,3,"y")]
        with self.assertRaises(InterruptedError):
            self.dev.apply(page,crash=True)
        self.assertEqual(self.dev.cursor,0)
        self.dev.apply(page)
        self.dev.apply(page)
        self.assertEqual(self.dev.cursor,2)

    def test_gap_and_remap(self):
        self.dev.apply([(1,1,"x")])
        for bad in [(3,2,"y"),(1,1,"z"),(2,1,"x")]:
            with self.assertRaises(ValueError):
                self.dev.apply([bad])
        self.assertEqual(self.dev.cursor,1)

    def test_53(self):
        for i in range(53):
            self.db.commit("a",str(i),"b","small",i+1)
        for count in (20,20,13,0):
            page=self.db.page("b",self.dev.cursor)
            self.assertEqual(len(page),count)
            self.dev.apply(page)

class Wire(unittest.TestCase):
    def test_samples(self):
        s,t = socket.socketpair()
        with s,t:
            for line in (root/"examples/frames.jsonl").read_text().splitlines():
                obj=json.loads(line)
                data=encode(obj)
                self.assertEqual(struct.unpack("!I",data[:4])[0],len(data)-4)
                s.sendall(data)
                self.assertEqual(read_one(t),obj)

    def test_bounds(self):
        for n in [0,65537,0xffffffff]:
            s,t = socket.socketpair()
            with s,t:
                s.sendall(struct.pack("!I",n))
                with self.assertRaises(ValueError):
                    read_one(t)
        self.assertEqual(len(encode({"a":"x"*65528})),65540)
        with self.assertRaises(ValueError):
            encode({"a":"x"*65529})

    def test_short_eof(self):
        s,t = socket.socketpair()
        with s,t:
            s.sendall(encode({"a":"x"})[:-1])
            s.shutdown(socket.SHUT_WR)
            with self.assertRaises(EOFError):
                read_one(t)

    def test_split_at_every_byte(self):
        obj={"v":1,"type":"PING","rid":"split"}
        class Reader:
            def __init__(self):
                self.data=encode(obj)*2
            def recv(self,n):
                part,self.data=self.data[:1],self.data[1:]
                return part
        reader=Reader()
        self.assertEqual([read_one(reader),read_one(reader)],[obj,obj])

class PlanCheck(unittest.TestCase):
    def test_ignores_code_spans_and_keeps_real_links(self):
        sample = (
            "inline `[self = shared_from_this()](mysql::error_code)`\n"
            "nested `` `[a](b)` ``\n"
            "```cpp\nauto fn = [x](int y) { return x + y; };\n```\n"
            "code label [`src`](missing.md) and [ok](https://example.com) and [sec](#anchor)\n"
        )
        self.assertEqual(markdown_links(sample), ["missing.md"])

    def test_repo_check_plan_passes(self):
        res = subprocess.run([sys.executable, "-B", str(root / "tools/check_plan.py")],
                             capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
