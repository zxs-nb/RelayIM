"""双 PTY 演练。无参数时只测 CLI，传入两个构建产物时走真实回环和 MySQL。"""
import contextlib
import os
from pathlib import Path
import pty
import re
import secrets
import select
import socket
import subprocess
import sys
import termios

CLI = Path("clients/cli/main.py")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def scripted_client():
    # 只模拟固定的响应序列，用于不具备 TCP 权限的 CLI 测试。
    sys.path.insert(0, str(CLI.resolve().parent))
    import main
    import wire

    class Script:
        def __init__(self):
            self.answers = iter(sys.argv[2:])
            self.data = b""

        def fileno(self):
            return read_fd

        def sendall(self, data):
            self.data = data
            msg = wire.read_one(self)
            if msg["type"] == "SYNC":
                self.data = wire.encode(dict(v=1, type="PAGE", rid=msg["rid"], items=[],
                                             next=msg["after"], more=False))
                return
            expected, result = next(self.answers).split("/")
            require(expected == msg["type"] and msg["v"] == 1, "request order")
            reply = dict(v=1, rid=msg["rid"], type=result)
            if expected != "PING":
                require(len(msg["password"]) == 32, "missing input")
                if result in ("AUTH_FAILED", "ALREADY_LOGGED_IN"):
                    reply.update(type="ERROR", code=result, retryable=False)
                else:
                    reply.update(uid="7")
                    if result == "LOGGED_IN":
                        reply.update(node="A")
            self.data = wire.encode(reply)

        def recv(self, n):
            data, self.data = self.data[:n], self.data[n:]
            return data

    read_fd, write_fd = os.pipe()
    try:
        main.interact(Script(), "offline")
    finally:
        os.close(read_fd)
        os.close(write_fd)


class Terminal:
    def __init__(self, port, script, inputs, profile="lab", *, extra=()):
        self.inputs = inputs
        self.master, slave = pty.openpty()
        args = ([str(CLI), "--port", port, "--profile", profile, *extra] if port
                else [__file__, "--script", *script.split()])
        try:
            self.process = subprocess.Popen([sys.executable, "-B", *args], stdin=slave,
                                            stdout=slave, stderr=slave, start_new_session=True)
        finally:
            os.close(slave)

    def read(self, prompt=b"relay> "):
        data = b""
        while prompt not in data:
            require(select.select([self.master], [], [], 12)[0], "CLI timeout")
            data += os.read(self.master, 4096)
        require(not any(p in data for p in self.inputs), "unexpected terminal echo")
        return data

    def command(self, line, expected, password=None):
        os.write(self.master, line.encode() + b"\n")
        if password:
            self.read(b"Password: ")
            require(not termios.tcgetattr(self.master)[3] & termios.ECHO, "echo enabled")
            os.write(self.master, password + b"\n")
        reply = self.read()
        require(expected in reply, "unexpected CLI response: " + expected.decode())
        return reply

    def quit(self):
        os.write(self.master, b"quit\n")
        require(self.process.wait(timeout=5) == 0, "CLI exit")

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        os.close(self.master)


def read_uid(reply):
    matches = re.findall(rb"(?<!\S)uid=[1-9][0-9]*(?!\S)", reply)
    require(len(matches) == 1, "expected one complete uid")
    return matches[0]


def rehearse(port, inputs):
    good, wrong = inputs
    name = "m04_" + secrets.token_hex(6)
    login = "login " + name
    with contextlib.ExitStack() as cleanup:
        def start(script):
            terminal = Terminal(port, script, inputs)
            cleanup.callback(terminal.close)
            terminal.read()
            return terminal

        reg = start("REGISTER/REGISTERED PING/PONG")
        registered = reg.command("register " + name, b"REGISTERED", good)
        uid = read_uid(registered)
        reg.command("status", b"anonymous")
        reg.quit()
        old = start("LOGIN/AUTH_FAILED LOGIN/LOGGED_IN")
        old.command(login, b"AUTH_FAILED", wrong)
        first = old.command(login, b"LOGGED_IN", good)
        require(read_uid(first) == uid and b"node=A" in first.split(), "first uid or node")
        new = start("LOGIN/LOGGED_IN PING/PONG LOGIN/ALREADY_LOGGED_IN")
        second = new.command(login, b"LOGGED_IN", good)
        require(read_uid(second) == uid and b"node=A" in second.split(), "second uid or node")
        old.quit()
        require(read_uid(new.command("status", b"PONG")) == uid, "new session lost")
        new.command(login, b"ALREADY_LOGGED_IN", good)
        new.quit()
    print(f"fixture={name} {uid.decode()} wrong=AUTH_FAILED node=A old=closed new=PONG echo=off")


def interrupted_cli(inputs):
    sys.path.insert(0, str(Path("tools").resolve()))
    import wire

    with socket.create_server(("127.0.0.1", 0)) as listener:
        listener.settimeout(5)
        port = str(listener.getsockname()[1])
        result = subprocess.run([sys.executable, "-B", str(CLI), "--port", port],
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
        require(result.returncode == 1 and "交互终端".encode() in result.stderr, "non-TTY accepted")
        with contextlib.closing(Terminal(port, None, inputs)) as terminal:
            terminal.read()
            with listener.accept()[0] as client:
                client.settimeout(5)
                os.write(terminal.master, b"login truncated\n")
                terminal.read(b"Password: ")
                require(not termios.tcgetattr(terminal.master)[3] & termios.ECHO, "echo enabled")
                os.write(terminal.master, inputs[0] + b"\n")
                request = wire.read_one(client)
                require(request["type"] == "LOGIN", "expected login")
                client.sendall(wire.encode(dict(v=1, rid=request["rid"], type="LOGGED_IN",
                                                uid="1", node="A"))[:-1])
            output = terminal.read("请重新连接".encode())
            require(b"LOGGED_IN" not in output and terminal.process.wait(timeout=5) == 1,
                    "truncated login accepted")
    print("non_tty=rejected truncated_login=rejected")


def integration(server, migrate, inputs):
    interrupted_cli(inputs)
    subprocess.run([migrate, "db/migrations"], check=True, timeout=20)
    with subprocess.Popen([server, "--auth", "1", "--port", "0", "--threads", "4"],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            first = proc.stdout.readline()
            match = re.fullmatch(rb"listening=127\.0\.0\.1:([0-9]+) threads=4\n", first)
            require(match, "node startup")
            rehearse(match[1].decode(), inputs)
        finally:
            proc.terminate()
            try:
                log = first + proc.communicate(timeout=12)[0]
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
        require(not any(p in log for p in inputs), "unexpected input in server log")
        require(proc.returncode == 0 and re.fullmatch(
            rb"closed=3 timeouts=0 rejected=0 overloads=0 logins=2 active=0 bytes=0\n",
            log[len(first):]), "unexpected server output or incomplete drain")
        print("mysql+tcp server_log=OK")


if __name__ == "__main__":
    inputs = tuple(secrets.token_hex(16).encode() for _ in range(2))
    if len(sys.argv) == 1:
        require(read_uid(b"uid=1") != read_uid(b"uid=10"), "uid prefix collision")
        print("offline scripted responses")
        rehearse(None, inputs)
    elif sys.argv[1] == "--script":
        scripted_client()
    else:
        integration(*sys.argv[1:], inputs)
