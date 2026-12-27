"""双 PTY 演练。无参数时只测 CLI，传入两个构建产物时走真实回环和 MySQL。"""
import contextlib
import os
from pathlib import Path
import pty
import re
import secrets
import select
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

        def sendall(self, data):
            self.data = data
            msg = wire.read_one(self)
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

    main.interact(Script(), "offline")


class Terminal:
    def __init__(self, port, script, inputs):
        self.inputs = inputs
        self.master, slave = pty.openpty()
        args = ([str(CLI), "--port", port, "--profile", "lab"] if port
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
        uid = re.search(rb"uid=[1-9][0-9]*", registered).group()
        reg.command("status", b"anonymous")
        reg.quit()
        old = start("LOGIN/AUTH_FAILED LOGIN/LOGGED_IN")
        old.command(login, b"AUTH_FAILED", wrong)
        require(uid in old.command(login, b"LOGGED_IN", good), "first uid")
        new = start("LOGIN/LOGGED_IN PING/PONG LOGIN/ALREADY_LOGGED_IN")
        require(uid in new.command(login, b"LOGGED_IN", good), "second uid")
        old.quit()
        require(uid in new.command("status", b"PONG"), "new session lost")
        new.command(login, b"ALREADY_LOGGED_IN", good)
        new.quit()
    print(f"fixture={name} {uid.decode()} wrong=AUTH_FAILED node=A old=closed new=PONG echo=off")


def integration(server, migrate, inputs):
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
        require(proc.returncode == 0 and b"active=0 bytes=0" in log, "node drain")
        require(b"logins=2 " in log, "successful login count")
        require(not any(p in log for p in inputs), "unexpected input in server log")
        print("mysql+tcp server_log=OK")


if __name__ == "__main__":
    inputs = tuple(secrets.token_hex(16).encode() for _ in range(2))
    if len(sys.argv) == 1:
        print("offline scripted responses")
        rehearse(None, inputs)
    elif sys.argv[1] == "--script":
        scripted_client()
    else:
        integration(*sys.argv[1:], inputs)
