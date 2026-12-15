"""Linux publish smoke tests. All network traffic stays on loopback."""

from contextlib import contextmanager
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import tempfile
import termios
import unittest


DIST = Path(os.environ.get("ASSH_TEST_DIST", Path(__file__).resolve().parents[1] / "dist"))
HOST = "127.0.0.1"
ENV = dict(os.environ, ASSH_PASSWORD="smoke-test")


def free_port():
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        return str(sock.getsockname()[1])


@contextmanager
def background(args, cwd, greeting, env=ENV):
    with subprocess.Popen(args, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as child:
        try:
            if not select.select([child.stdout], [], [], 10)[0]:
                raise TimeoutError(f"Waiting for {args[0]}")
            line = child.stdout.readline()
            if greeting not in line:
                raise RuntimeError(f"Unexpected startup output from {args[0]}: {line!r}")
            yield child
        finally:
            child.kill()


class Smoke(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.local = Path(temp.name).resolve() / "local"
        self.remote = self.local.with_name("remote")
        self.local.mkdir()
        (self.remote / "some files").mkdir(parents=True)
        (self.remote / "some files/note.txt").write_bytes(b"one\r\ntwo")
        self.port = free_port()
        self.server = [DIST / "asshd", "--bind", HOST, "-p", self.port]
        self.client = [DIST / "assh", "-p", self.port]

    def cli(self, *args, code=0, lines="", env=ENV, mode=None):
        flags = self.mode if mode is None else mode
        result = subprocess.run([*self.client, *flags, HOST, *args], cwd=self.local,
                                env=env, input=lines, capture_output=True, text=True,
                                timeout=10)
        self.assertEqual(result.returncode, code, (args, result.stderr))
        return (result.stderr if code else result.stdout).rstrip("\n")

    def test_requires_password(self):
        env = ENV.copy()
        del env["ASSH_PASSWORD"]
        for settings in (env, dict(ENV, ASSH_PASSWORD="")):
            result = subprocess.run(self.server, cwd=self.remote, env=settings,
                                    input=b"piped input\n", capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"ASSH_PASSWORD", result.stderr)

    def test_diagnostics_and_server_log(self):
        # Fixed local stand-ins keep the tests independent of installed SDKs.
        tools = self.remote.parent / "test tools"
        tools.mkdir()
        for name in ("dotnet", "gcc"):
            tool = tools / name
            tool.write_text('#!/bin/sh\n[ -z "${ASSH_PASSWORD+x}" ] || exit 1\n'
                            'echo "${0##*/} received $*"\n')
            tool.chmod(0o700)
        self.mode = []
        with background(self.server, self.remote, "password required",
                        env=dict(ENV, PATH=str(tools))) as server:
            self.cli("pwd", env=dict(ENV, ASSH_PASSWORD="incorrect-login"), code=1)
            shell = self.cli(lines="dotnet --info\ngcc --version\nexit\n")
            self.assertIn("dotnet received --info", shell)
            self.assertIn("gcc received --version", shell)
            self.assertEqual(self.cli("exec", "gcc", "--version"), "gcc received --version")
            self.cli("dotnet", "--info", "extra", code=2)
            self.cli("gcc", "--version;", "echo", "extra", code=2)
            self.cli("unknown", code=2)
            self.cli("pull", "missing", code=2)
            self.cli("cat", "some files/note.txt")
            server.terminate()
            log, _ = server.communicate(timeout=5)
            self.assertIn("authentication failed", log)
            self.assertNotIn("incorrect-login", log)
            self.assertNotIn(ENV["ASSH_PASSWORD"], log)
            self.assertIn("asshd> dotnet --info\nasshd> gcc --version\n", log)
            self.assertIn("asshd> unknown\nasshd: Unsupported command", log)
            self.assertIn("asshd> pull missing\nasshd: Cannot open remote file", log)
            self.assertNotIn("gcc received", log)
            self.assertNotIn("one\ntwo", log)

        (tools / "gcc").write_text("#!/bin/sh\necho 'tool failed' >&2\nexit 1\n")
        (tools / "dotnet").write_text("#!/bin/sh\nprintf '%65537s' x\n")
        with background(self.server, self.remote, "password required",
                        env=dict(ENV, PATH=str(tools))):
            self.assertEqual(self.cli("gcc", "--version", code=2), "tool failed")
            self.assertIn("exceeds 64 KiB", self.cli("dotnet", "--info", code=2))
            self.assertEqual(self.cli("echo", "ready"), "ready")

        with background(self.server, self.remote, "password required",
                        env=dict(ENV, PATH=".")) as server:
            self.cli("gcc", "--version", code=2)
            server.terminate()
            log, _ = server.communicate(timeout=5)
            self.assertIn("gcc not found on the server's PATH", log)

    def test_terminal_password(self):
        master, terminal = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, terminal)
        original = termios.tcgetattr(terminal)
        env = ENV.copy()
        del env["ASSH_PASSWORD"]
        with background(self.server, self.remote, "password required"):
            for interrupt in (False, True):
                with subprocess.Popen([*self.client, HOST, "pwd"], stdin=terminal,
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      env=env) as client:
                    try:
                        self.assertTrue(select.select([client.stderr], [], [], 5)[0])
                        self.assertIn(b"password:", os.read(client.stderr.fileno(), 128))
                        self.assertFalse(termios.tcgetattr(terminal)[3] & termios.ECHO)
                        if interrupt:
                            client.send_signal(signal.SIGINT)
                        else:
                            os.write(master, (ENV["ASSH_PASSWORD"] + "\n").encode())
                        output, _ = client.communicate(timeout=5)
                        self.assertEqual(client.returncode, -signal.SIGINT if interrupt else 0)
                        if not interrupt:
                            self.assertEqual(output.decode().strip(), str(self.remote))
                        self.assertEqual(termios.tcgetattr(terminal), original)
                    finally:
                        client.kill()

    def test_cleartext(self):
        self.session([], "none")

    def test_encrypted(self):
        self.session(["--encrypt"], "chacha20-hmac-sha256")

    def session(self, mode, algorithm):
        self.mode = mode
        server = [*self.server, *mode]
        with background(server, self.remote, f"listening on {HOST}:{self.port} "):
            self.cli("status", env=dict(ENV, ASSH_PASSWORD="wrong"), code=1)
            self.cli("status", mode=[] if mode else ["--encrypt"], code=1)
            self.assertIn(f"encryption={algorithm} ", self.cli("status"))
            self.assertEqual(self.cli("pwd"), str(self.remote))
            self.assertEqual(self.cli("cd", ".."), str(self.remote.parent))
            self.assertEqual(self.cli("ls"), "some files/")
            self.assertEqual(self.cli("cat", "some files/note.txt"), "one\ntwo")
            self.assertEqual(self.cli("echo", "a" * 4091), "a" * 4091)

        (self.remote / "link").symlink_to(self.local)
        (self.remote / "limit").write_bytes(b"x" * 65536)
        (self.remote / "large").write_bytes(b"x" * 65537)
        with background([*server, "--root", self.remote], self.local, "password required"):
            self.assertEqual(self.cli("pwd"), "/")
            self.cli("cd", "..", code=2)
            self.cli("cd", "link", code=2)
            self.assertEqual(len(self.cli("cat", "limit")), 65536)
            self.cli("cat", "large", code=2)
            shell = self.cli(lines="cd some files\npwd\ncat note.txt\nexit\n")
            self.assertIn("assh> /some files\nassh> /some files\nassh> one\ntwo", shell)
            self.assertEqual(self.cli("pwd"), "/")

            data = bytes(range(256)) * 768 + b"end"
            (self.local / "input file").write_bytes(data)
            self.cli("push", "input file", "some files/upload")
            self.assertEqual((self.remote / "some files/upload").read_bytes(), data)
            self.cli("pull", "some files/upload")
            self.assertEqual((self.local / "upload").read_bytes(), data)
            self.cli("push", "input file", "limit", code=2)
            self.cli("pull", "limit", "upload", code=2)
            self.cli("push", "input file", "link/copy", code=2)
            self.cli("pull", "missing", "copy", code=2)
            self.assertFalse((self.local / "copy").exists())
            self.assertFalse(list(self.local.glob(".assh-*.part")))
            self.assertEqual((self.local / "upload").read_bytes(), data)
            self.assertEqual((self.remote / "limit").stat().st_size, 65536)
            self.check_http(algorithm)

    def check_http(self, algorithm):
        port = free_port()
        args = [*self.client, *self.mode, "--http", port, HOST]

        def request(command=None):
            conn = HTTPConnection(HOST, int(port), timeout=5)
            try:
                if command is None:
                    conn.request("GET", "/status")
                else:
                    conn.request("POST", "/command", json.dumps({"command": command}),
                                 {"Content-Type": "application/json"})
                reply = conn.getresponse()
                self.assertEqual(reply.status, 200)
                return json.load(reply)["output"]
            finally:
                conn.close()

        with background(args, self.local, f"http://{HOST}:{port}") as api:
            self.assertIn(f"encryption={algorithm} ", request())
            self.assertEqual(request("cd some files"), "/some files")
            self.assertEqual(request("cat note.txt"), "one\r\ntwo")
            self.assertEqual(request("pull note.txt"), "Pulled 8 bytes.")
            self.assertEqual((self.local / "note.txt").read_bytes(), b"one\r\ntwo")
            self.assertEqual(request("push note.txt copy"), "Pushed 8 bytes.")
            self.assertEqual((self.remote / "some files/copy").read_bytes(), b"one\r\ntwo")
            api.terminate()
            log, _ = api.communicate(timeout=5)
            self.assertIn("assh> status\n", log)
            self.assertIn("assh> cd some files\n", log)


if __name__ == "__main__":
    unittest.main(verbosity=2)
