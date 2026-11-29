#!/usr/bin/env python3
"""Client for the native port's --control-port socket.

The port takes control-script commands (port/src/harness/control_script.h) one
per line and answers each with `OK <bytes>` or `ERR <bytes>` followed by that
many bytes of text: everything the port printed while the command ran.

    # start a headless, step-locked session and talk to it
    python -m tools.port_control.client --launch --scene s01_e014 \\
        "run_until lead state == 10 max 600" "run_until lead state != 10" "print entities"

    # or talk to one already running with --control-port 28016
    python -m tools.port_control.client --port 28016 "print lead state"

Nothing here is authoritative about the game; it only carries text.
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import threading

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_EXE = os.path.join(REPO_ROOT, "port", "build", "msvc-Release", "orphen_port.exe")


class ControlError(Exception):
    """The port answered ERR: the command was understood to have failed."""


class TransportError(Exception):
    """The socket went away, or never came up."""


class PortControl:
    def __init__(self, port, host="127.0.0.1", timeout=120.0):
        self.host = host
        self.port = port
        self.timeout = timeout
        self._socket = None
        self._buffer = b""

    def connect(self):
        if self._socket is not None:
            return
        try:
            self._socket = socket.create_connection((self.host, self.port), timeout=self.timeout)
            self._socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError as error:
            self._socket = None
            raise TransportError("cannot reach the port on %s:%d: %s" % (self.host, self.port, error))
        self._buffer = b""

    def close(self):
        if self._socket is not None:
            try:
                self._socket.close()
            finally:
                self._socket = None

    def _read(self, count=None):
        """Reads up to the first newline (count None) or exactly count bytes."""
        while True:
            if count is None:
                newline = self._buffer.find(b"\n")
                if newline >= 0:
                    out, self._buffer = self._buffer[:newline], self._buffer[newline + 1:]
                    return out
            elif len(self._buffer) >= count:
                out, self._buffer = self._buffer[:count], self._buffer[count:]
                return out
            try:
                chunk = self._socket.recv(65536)
            except OSError as error:
                self.close()
                raise TransportError("lost the port mid-reply: %s" % error)
            if not chunk:
                self.close()
                raise TransportError("the port closed the connection")
            self._buffer += chunk

    def command(self, line, check=True):
        """Sends one command. Returns (ok, text); raises ControlError on ERR if check."""
        if "\n" in line:
            raise ValueError("one command per call")
        self.connect()
        try:
            self._socket.sendall(line.encode("utf-8") + b"\n")
        except OSError as error:
            self.close()
            raise TransportError("lost the port: %s" % error)
        header = self._read().decode("ascii", "replace").split()
        if len(header) != 2 or header[0] not in ("OK", "ERR"):
            self.close()
            raise TransportError("bad reply header: %r" % (header,))
        text = self._read(int(header[1])).decode("utf-8", "replace")
        ok = header[0] == "OK"
        if check and not ok:
            raise ControlError(text.strip() or "the port answered ERR")
        return ok, text


class PortProcess:
    """A port the client started, with its stdout drained so it cannot block."""

    def __init__(self, scene=None, headless=True, paused=True, extra=(), exe=None, log_path=None,
                 control_log=None):
        exe = exe or os.environ.get("ORPHEN_PORT_EXE", DEFAULT_EXE)
        if not os.path.exists(exe):
            raise TransportError("no port build at %s (port\\build-msvc.bat Release)" % exe)
        args = [exe, "--disc-root", "disc", "--no-audio", "--control-port", "0"]
        if scene:
            args += ["--scene", scene]
        if headless:
            args.append("--headless")
        elif paused:
            args.append("--paused")
        if control_log:
            args += ["--control-log", control_log]
        args += list(extra)
        self.args = args
        self.log_path = log_path
        self._log = open(log_path, "w", encoding="utf-8", errors="replace") if log_path else None
        self.process = subprocess.Popen(args, cwd=REPO_ROOT, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        self.port = None
        self.tail = []
        ready = threading.Event()

        def drain():
            for raw in self.process.stdout:
                line = raw.decode("utf-8", "replace").rstrip("\r\n")
                if self._log:
                    self._log.write(line + "\n")
                    self._log.flush()
                self.tail.append(line)
                del self.tail[:-200]
                if self.port is None:
                    match = re.match(r"\[control\] listening on 127\.0\.0\.1:(\d+)", line)
                    if match:
                        self.port = int(match.group(1))
                        ready.set()
            ready.set()

        threading.Thread(target=drain, daemon=True).start()
        ready.wait(30.0)
        if self.port is None:
            self.stop()
            raise TransportError("the port did not open a control socket:\n" + "\n".join(self.tail[-20:]))

    def alive(self):
        return self.process.poll() is None

    def stop(self):
        if self.alive():
            self.process.kill()
        self.process.wait(10.0)
        if self._log:
            self._log.close()
            self._log = None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, help="talk to a port already listening here")
    parser.add_argument("--launch", action="store_true", help="start a port for this session")
    parser.add_argument("--scene")
    parser.add_argument("--window", action="store_true", help="with --launch: windowed, started paused")
    parser.add_argument("--control-log", help="with --launch: write the session out as a script")
    parser.add_argument("commands", nargs="*", help="commands to send; none reads them from stdin")
    options = parser.parse_args()

    started = None
    if options.launch:
        started = PortProcess(scene=options.scene, headless=not options.window,
                              control_log=options.control_log)
        port = started.port
    elif options.port is not None:
        port = options.port
    else:
        parser.error("give --port or --launch")

    control = PortControl(port)
    failed = False
    try:
        lines = options.commands or (line.strip() for line in sys.stdin)
        for line in lines:
            if not line:
                continue
            ok, text = control.command(line, check=False)
            sys.stdout.write("> %s\n%s" % (line, text))
            if not ok:
                failed = True
                sys.stdout.write("(ERR)\n")
        if started:
            control.command("quit", check=False)
    finally:
        control.close()
        if started:
            started.stop()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
