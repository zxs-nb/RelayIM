"""好友列表按 peer 独立翻页，不读写收件箱进度。"""
import re
import secrets

import outbox
import wire


def page(reply, after, limit, uid):
    rows, more = reply.get("items"), reply.get("more")
    if (reply.get("type") != "FRIENDS" or not isinstance(rows, list) or len(rows) > limit
            or type(more) is not bool or (more and not rows)):
        raise ValueError
    cursor = after
    for item in rows:
        if (not isinstance(item, dict) or not outbox.valid_id(item.get("peer"))
                or int(item["peer"]) <= int(cursor) or item["peer"] == uid
                or (item.get("state"), item.get("direction")) not in
                (("accepted", "both"), ("pending", "in"), ("pending", "out"))):
            raise ValueError
        cursor = item["peer"]
    if reply.get("next") != cursor:
        raise ValueError
    print(f"rid={reply['rid']} FRIENDS rows={len(rows)} next={cursor} more={more}")
    for item in rows:
        print(f"peer={item['peer']} state={item['state']} direction={item['direction']}")


def command(sock, receiver, args):
    rid = secrets.token_hex(8)
    if args[0] == "friends":
        after = args[1] if len(args) > 1 else "0"
        limit = args[2] if len(args) > 2 else "20"
        if (len(args) > 3 or (after != "0" and not outbox.valid_id(after))
                or not re.fullmatch(r"[1-9]|[1-4][0-9]|50", limit)):
            print("用法 friends [AFTER [LIMIT]]，LIMIT 为 1 至 50")
            return
        msg = dict(type="FRIEND_LIST", after=after, limit=int(limit))
    else:
        if len(args) != 2 or not outbox.valid_id(args[1]):
            print(f"用法 {args[0]} UID，UID 为正十进制数")
            return
        if args[0] == "friend-request":
            msg = dict(type="FRIEND_REQUEST", to=args[1])
        else:
            msg = dict(type="FRIEND_ACCEPT", peer=args[1])
    sock.sendall(wire.encode(dict(v=1, rid=rid, **msg)))
    reply = receiver.read_reply(sock, rid)
    if reply.get("type") == "ERROR":
        code = reply.get("code")
        if (code not in ("FORBIDDEN", "NOT_FOUND", "BAD_REQUEST", "AUTH_REQUIRED")
                and code not in outbox.TRANSIENT) or reply.get("retryable") is not (code in outbox.TRANSIENT):
            raise ValueError
        print(f"rid={rid} ERROR {code}")
    elif args[0] == "friends":
        page(reply, after, int(limit), receiver.account.split(":")[1])
    elif (reply.get("type") == "FRIEND_STATE" and reply.get("peer") == args[1]
          and (reply.get("state") == "accepted"
               or (args[0] == "friend-request" and reply.get("state") == "pending"))):
        print(f"rid={rid} FRIEND_STATE peer={args[1]} state={reply['state']}")
    else:
        raise ValueError
