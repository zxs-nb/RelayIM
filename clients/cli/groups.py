"""建群键与发送键分开保存。加入只需原 gid 即可重试。"""
import secrets
import uuid

import outbox
import wire


def command(sock, receiver, line):
    op, _, arg = line.partition(" ")
    db, account = receiver.db, receiver.account
    if op == "group-join":
        if not outbox.valid_id(arg):
            print("group-join GID")
            return
        fields = dict(type="JOIN_GROUP", gid=arg)
    else:
        db.execute("""CREATE TABLE IF NOT EXISTS group_creates(
            account TEXT NOT NULL, cid TEXT NOT NULL, name TEXT NOT NULL, gid TEXT,
            PRIMARY KEY(account,cid))""")
        if op == "group-create":
            if not 1 <= len(arg.encode()) <= 64:
                print("群名需为 1 至 64 字节")
                return
            cid, name = str(uuid.uuid4()), arg
            with db:
                db.execute("INSERT INTO group_creates VALUES(?,?,?,NULL)", (account, cid, name))
        else:
            cid = arg
            row = db.execute("SELECT name FROM group_creates WHERE account=? AND cid=?",
                             (account, cid)).fetchone()
            if not row:
                print("当前账号无此建群记录")
                return
            name, = row
        print(f"create_cid={cid}", flush=True)
        fields = dict(type="CREATE_GROUP", cid=cid, name=name)
    rid = secrets.token_hex(8)
    sock.sendall(wire.encode(dict(v=1, rid=rid, **fields)))
    reply = receiver.read_reply(sock, rid)
    if reply.get("type") == "ERROR":
        code = reply.get("code")
        if (code not in outbox.TRANSIENT | outbox.REJECTED | {"GROUP_FULL"}
                or reply.get("retryable") is not (code in outbox.TRANSIENT)):
            raise ValueError
        print(f"rid={rid} ERROR {code}")
        return
    gid = reply.get("gid")
    if (not outbox.valid_id(gid) or reply != dict(v=1, rid=rid, type="GROUP", gid=gid)
            or gid != fields.get("gid", gid)):
        raise ValueError
    if op != "group-join":
        with db:
            updated = db.execute("""UPDATE group_creates SET gid=?
                WHERE account=? AND cid=? AND (gid IS NULL OR gid=?)""", (gid, account, cid, gid))
            if updated.rowcount != 1:
                raise ValueError
    print(f"rid={rid} GROUP gid={gid}")
