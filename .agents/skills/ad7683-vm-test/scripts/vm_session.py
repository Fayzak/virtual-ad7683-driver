#!/usr/bin/env python3
"""Run individual VM checks through one SSH terminal and one sudo ticket."""

import argparse
import json
import os
import re
import selectors
import shlex
import socket
import subprocess
import sys
import time
import uuid
from pathlib import Path


class SessionError(Exception):
    pass


class Terminal:
    def __init__(self, process):
        self.process = process

    def send(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def execute(self, argv, authorize=False):
        token = uuid.uuid4().hex
        prompt = f"{token} password: ".encode()
        if authorize:
            argv = ["sudo", "-p", prompt.decode(), "-v"]

        # Send one complete shell line, so sudo can read the next input itself.
        line = f"{shlex.join(argv)}; printf '\\n{token}=%s\\n' \"$?\"\n"
        data = line.encode()
        if len(data) > 4000 or b"\n" in data[:-1]:
            return {"status": 2, "output": "Send a single command under 4000 bytes.\n"}

        self.send(data)
        end = re.compile(rb"\n" + token.encode() + rb"=(\d+)\n")
        output = bytearray()
        prompted = False
        deadline = time.monotonic() + 180
        with selectors.DefaultSelector() as selector:
            selector.register(self.process.stdout, selectors.EVENT_READ)
            while selector.select(max(0, deadline - time.monotonic())):
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk:
                    raise SessionError("SSH terminal closed.")
                output.extend(chunk)
                match = end.search(output)
                if match:
                    status = int(match[1])
                    if authorize:
                        if status:
                            raise SessionError("sudo authorization failed.")
                        message = "Sudo ticket created.\n" if prompted else "Sudo ticket already valid.\n"
                        return {"status": 0, "output": message}
                    return {"status": status, "output": output[:match.start()].decode(errors="replace")}
                if authorize and prompt in output:
                    if prompted:
                        raise SessionError("sudo rejected the password.")
                    prompted = True
                    output.clear()
                    self.authorize()
                if time.monotonic() >= deadline:
                    break
        raise SessionError("SSH terminal timed out.")

    def authorize(self):
        dialog = subprocess.run(
            ["kdialog", "--title", "AD7683 VM", "--password", "Пароль sudo для тестовой VM"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            timeout=120,
        )
        secret = dialog.stdout.removesuffix(b"\n")
        if dialog.returncode or not secret:
            raise SessionError("Protected password entry canceled.")
        if len(secret) > 1000 or any(b < 32 or b == 127 for b in secret):
            raise SessionError("Password contains characters unsupported by the SSH terminal.")
        self.send(secret + b"\n")


def send_response(conn, response):
    try:
        conn.sendall(json.dumps(response).encode())
    except BrokenPipeError:
        pass


def serve(args):
    parent = args.socket.parent.stat()
    if parent.st_uid != os.getuid() or parent.st_mode & 0o077:
        raise SessionError("Create a private socket directory with mktemp -d.")

    ssh = ["ssh", "-tt", "-e", "none", "-o", "BatchMode=yes",
           "-o", "StrictHostKeyChecking=yes", "-o", "ConnectTimeout=5",
           "-o", "ServerAliveInterval=20", "-o", "ServerAliveCountMax=2"]
    if args.ssh_config:
        ssh.extend(["-F", args.ssh_config])
    ssh.extend(["--", args.destination,
                "stty -echo -onlcr && export ENV=/dev/null PS1= PS2= && exec /bin/sh -i"])

    with socket.socket(socket.AF_UNIX) as server:
        server.bind(str(args.socket))
        try:
            server.listen(1)
            server.settimeout(900)
            with subprocess.Popen(ssh, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT) as process:
                try:
                    terminal = Terminal(process)
                    terminal.execute(["true"])
                    print("SSH terminal ready", flush=True)
                    while True:
                        conn, _ = server.accept()
                        with conn, conn.makefile() as request_file:
                            action, argv = json.loads(request_file.readline())
                            if action == "close":
                                send_response(conn, {"status": 0, "output": "SSH terminal closed.\n"})
                                return 0
                            try:
                                response = terminal.execute(argv, authorize=action == "authorize")
                            except (OSError, SessionError, subprocess.TimeoutExpired) as exc:
                                send_response(conn, {"status": 1, "output": f"{exc}\n"})
                                return 1
                            send_response(conn, response)
                finally:
                    if process.poll() is None:
                        process.terminate()
        finally:
            args.socket.unlink()


def client(args):
    argv = getattr(args, "argv", [])
    if args.action == "run" and not argv:
        raise SessionError("Specify the command to run.")
    with socket.socket(socket.AF_UNIX) as conn:
        conn.connect(str(args.socket))
        conn.sendall((json.dumps([args.action, argv]) + "\n").encode())
        with conn.makefile() as response_file:
            response = json.load(response_file)
    sys.stdout.write(response["output"])
    return response["status"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("socket", type=Path)
    commands = parser.add_subparsers(dest="action", required=True)
    start = commands.add_parser("serve", help="open a persistent SSH terminal")
    start.add_argument("destination")
    start.add_argument("--ssh-config")
    commands.add_parser("authorize", help="create a sudo ticket through protected input")
    commands.add_parser("run", help="run one shell command in the terminal").add_argument(
        "argv", nargs=argparse.REMAINDER)
    commands.add_parser("close", help="close the terminal")
    args = parser.parse_args()
    try:
        return serve(args) if args.action == "serve" else client(args)
    except (OSError, SessionError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
