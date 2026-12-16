"""Linux and macOS publish smoke tests. All network traffic stays on loopback."""

from contextlib import contextmanager
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unittest


DIST = Path(os.environ.get("ASSH_TEST_DIST", Path(__file__).resolve().parents[1] / "dist"))
HOST = "127.0.0.1"
ENV = dict(os.environ, ASSH_PASSWORD="smoke-test")
SERVER_OS = "macos" if sys.platform == "darwin" else "linux"


def process_running(pid):
    try:
        os.kill(int(str(pid).strip()), 0)
    except (ProcessLookupError, ValueError):
        return False
    except PermissionError:
        return True
    return True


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
        self.client = [DIST / "assh", HOST, "-p", self.port]

    def cli(self, *args, code=0, lines="", env=ENV, mode=None):
        flags = self.mode if mode is None else mode
        result = subprocess.run([*self.client, *flags, *args], cwd=self.local,
                                env=env, input=lines, capture_output=True, text=True,
                                timeout=10)
        self.assertEqual(result.returncode, code, (args, result.stderr))
        # Output is printed as it arrives. A failure adds its reason on stderr.
        return (result.stdout + result.stderr if code else result.stdout).rstrip("\n")

    def wait_until(self, condition):
        for _ in range(100):
            if condition():
                return
            time.sleep(0.05)
        self.fail("Timed out waiting for the server.")

    @contextmanager
    def bridge(self):
        port = free_port()
        with background([*self.client, *self.mode, "--http", port], self.local,
                        f"http://{HOST}:{port}") as api:
            self.http_port = int(port)
            yield api

    def http(self, command=None, status=200):
        conn = HTTPConnection(HOST, self.http_port, timeout=10)
        try:
            if command is None:
                conn.request("GET", "/status")
            else:
                conn.request("POST", "/command", json.dumps({"command": command}),
                             {"Content-Type": "application/json"})
            reply = conn.getresponse()
            self.assertEqual(reply.status, status, command)
            return json.load(reply)["output"]
        finally:
            conn.close()

    @contextmanager
    def stream(self, command):
        """POST /stream: yields a function that reads the next JSON line."""
        conn = HTTPConnection(HOST, self.http_port, timeout=10)
        reply = None
        try:
            conn.request("POST", "/stream", json.dumps({"command": command}),
                         {"Content-Type": "application/json"})
            reply = conn.getresponse()
            self.assertEqual(reply.status, 200)
            yield lambda: json.loads(reply.readline())
        finally:
            # The reply shares the socket, which stays open until both are closed.
            if reply:
                reply.close()
            conn.close()

    def test_requires_password(self):
        env = ENV.copy()
        del env["ASSH_PASSWORD"]
        for settings in (env, dict(ENV, ASSH_PASSWORD="")):
            result = subprocess.run(self.server, cwd=self.remote, env=settings,
                                    input=b"piped input\n", capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"ASSH_PASSWORD", result.stderr)

    def test_host_shell_and_server_log(self):
        self.mode = []
        real = self.remote / "real"
        real.mkdir()
        (self.remote / "link").symlink_to(real)
        with background(self.server, self.remote, "exec=on") as server:
            self.cli("pwd", env=dict(ENV, ASSH_PASSWORD="incorrect-login"), code=1)
            self.assertIn(" exec=on", self.cli("status"))
            # The host shell starts in the session directory without the password.
            self.assertEqual(self.cli("pwd | tr a-z A-Z; echo ${ASSH_PASSWORD-unset}"),
                             f"{str(self.remote).upper()}\nunset")
            self.assertEqual(self.cli("exec", "echo", "$((6 * 7))"), "42")
            # HOST comes first. Options after the command belong to the command.
            self.assertEqual(self.cli("printf", "%s", "-p", "--encrypt"), "-p--encrypt")
            for wrong in (["-p", self.port, HOST, "pwd"], [HOST, "--encypt", "pwd"]):
                result = subprocess.run([DIST / "assh", *wrong], env=ENV, capture_output=True,
                                        stdin=subprocess.DEVNULL, timeout=5)
                self.assertEqual(result.returncode, 2)
                self.assertIn(b"Usage: assh HOST", result.stdout)
            self.assertEqual(self.cli("echo", "plain text"), "plain text")
            shell = self.cli(lines="cd link\npwd\necho data > made.txt\ncat made.txt\n"
                                   "cd .. && ls -d real\nls -d .\ncd '../some files'\nexit\n")
            self.assertIn(f"assh> {real}\nassh> {real}\nassh> \nassh> data\n"
                          f"assh> real\nassh> .\nassh> {self.remote}/some files\n", shell)
            self.assertEqual((real / "made.txt").read_text(), "data\n")

            self.assertEqual(self.cli("echo partial; exit 3", code=2), "partial\n[exit 3]")
            self.assertIn("[exit 127]", self.cli("missing-program", "--version", code=2))
            self.assertEqual(self.cli("printf 'a\\377b\\033c'"), "a?b?c")
            # The CLI prints output as it arrives, so nothing is cut at 64 KiB.
            big = self.cli("seq 1 20000")
            self.assertTrue(big.startswith("1\n2\n"))
            self.assertTrue(big.endswith("\n19999\n20000"))
            self.assertEqual(big.count("\n"), 19999)
            # Each session has its own process: a second client works while the first waits.
            with subprocess.Popen([*self.client, "echo first; sleep 2; echo second"],
                                  cwd=self.local, env=ENV, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, text=True) as slow:
                try:
                    self.assertTrue(select.select([slow.stdout], [], [], 10)[0])
                    self.assertEqual(slow.stdout.readline(), "first\n")
                    self.assertEqual(self.cli("echo", "fast"), "fast")
                    self.assertIsNone(slow.poll())
                    self.assertEqual(slow.communicate(timeout=10)[0], "second\n")
                    self.assertEqual(slow.returncode, 0)
                finally:
                    slow.kill()
            self.cli("pull", "missing", code=2)
            self.cli("cat", "some files/note.txt")

            # A client that leaves stops its command and frees the server.
            with subprocess.Popen([*self.client, "echo $$ > pid; exec sleep 60"],
                                  cwd=self.local, env=ENV, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL) as client:
                try:
                    pid = self.remote / "pid"
                    for _ in range(100):
                        if pid.exists() and pid.read_text().strip():
                            break
                        time.sleep(0.05)
                    command = pid.read_text().strip()
                    self.assertTrue(process_running(command))
                finally:
                    client.kill()
            self.assertEqual(self.cli("echo", "next"), "next")
            # The session that lost its client is another process.
            self.wait_until(lambda: not process_running(command))

            server.terminate()
            log, _ = server.communicate(timeout=5)
            self.assertIn("authentication failed", log)
            self.assertNotIn("incorrect-login", log)
            self.assertNotIn(ENV["ASSH_PASSWORD"], log)
            self.assertIn("asshd> echo partial; exit 3\nasshd: [exit 3]\n", log)
            self.assertIn("asshd> pull missing\nasshd: Cannot open remote file", log)
            self.assertIn("asshd: Client disconnected during a command", log)
            self.assertNotIn("partial\n", log)
            self.assertNotIn("one\ntwo", log)

        # --no-exec and --root keep only the portable commands.
        for limit in (["--no-exec"], ["--root", "."]):
            with background([*self.server, *limit], self.remote, "exec=off") as server:
                self.assertIn(" exec=off", self.cli("status"))
                self.assertIn(f"os={SERVER_OS}\n", self.cli("os"))
                self.assertEqual(self.cli("echo", "$HOME"), "$HOME")
                self.assertIn("Unsupported command", self.cli("uname", code=2))
                self.cli("ls", "-la", code=2)
                self.cli("cd", "link", code=2)
                server.terminate()
                log, _ = server.communicate(timeout=5)
                self.assertIn("asshd> uname\nasshd: Unsupported command", log)

    def test_http_streams_and_runs_requests_together(self):
        self.mode = []
        with background(self.server, self.remote, "exec=on"), self.bridge() as api:
            # The bridge prints all output. Drain it so a long reply cannot fill the pipe.
            threading.Thread(target=api.stdout.read, daemon=True).start()
            self.assertEqual(self.http("echo partial; exit 3", 422), "partial\n[exit 3]")
            big = self.http("seq 1 20000")
            self.assertTrue(big.startswith("[earlier output truncated]\n"))
            self.assertTrue(big.endswith("\n19999\n20000"))
            self.assertLessEqual(len(big), 65536)

            # A streamed request reports output before the command ends. Meanwhile
            # another request runs on its own session, in the shared directory.
            inside = f"{self.remote}/some files"
            self.assertEqual(self.http("cd some files"), inside)
            with self.stream("echo first; sleep 2; echo second") as event:
                self.assertEqual(event(), {"output": "first\n"})
                self.assertEqual(self.http("pwd"), inside)
                self.assertEqual(self.http("cd .."), str(self.remote))
                self.assertEqual(event(), {"output": "second\n"})
                self.assertEqual(event(), {"ok": True, "output": ""})
            self.assertEqual(self.http("pwd"), str(self.remote))
            with self.stream("echo partial; exit 3") as event:
                self.assertEqual(event(), {"output": "partial\n"})
                self.assertEqual(event(), {"ok": False, "output": "[exit 3]"})

            # An HTTP client that leaves stops its command.
            with self.stream("echo $$ > pid; echo started; exec sleep 60") as event:
                self.assertEqual(event(), {"output": "started\n"})
                command = (self.remote / "pid").read_text().strip()
                self.assertTrue(process_running(command))
            self.wait_until(lambda: not process_running(command))
            self.assertEqual(self.http("echo after"), "after")

    def test_terminal_password(self):
        master, terminal = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, terminal)
        original = termios.tcgetattr(terminal)
        env = ENV.copy()
        del env["ASSH_PASSWORD"]
        with background(self.server, self.remote, "password required"):
            for interrupt in (False, True):
                with subprocess.Popen([*self.client, "pwd"], stdin=terminal,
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
            status = self.cli("status")
            self.assertIn(f"encryption={algorithm} ", status)
            self.assertIn(" transfers=pull,push,replace,tree output=stream ", status)
            # A client asks which system it talks to before it forms commands and paths.
            system = dict(line.split("=", 1) for line in self.cli("os").split("\n"))
            self.assertEqual(list(system), ["os", "name", "version", "arch", "shell", "separator"])
            self.assertEqual((system["os"], system["shell"], system["separator"]),
                             (SERVER_OS, "/bin/sh", "/"))
            self.assertTrue(system["name"] and system["version"] and system["arch"])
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

            # -f replaces an existing file on the receiving side, never a directory.
            (self.local / "small").write_bytes(b"new")
            (self.remote / "some files/upload").chmod(0o750)
            self.assertEqual(self.cli("push", "-f", "small", "some files/upload"),
                             "Pushed 3 bytes.")
            self.assertEqual((self.remote / "some files/upload").read_bytes(), b"new")
            self.assertEqual((self.remote / "some files/upload").stat().st_mode & 0o777, 0o750)
            self.assertEqual(self.cli("pull", "-f", "some files/upload", "upload"),
                             "Pulled 3 bytes.")
            self.assertEqual((self.local / "upload").read_bytes(), b"new")
            self.cli("push", "-f", "small", "some files", code=2)
            self.cli("push", "-x", "small", "other", code=2)
            self.assertFalse((self.remote / "other").exists())

            # -r copies a directory with its subdirectories, including empty
            # ones. Links are left out.
            tree = self.local / "tree"
            (tree / "sub dir").mkdir(parents=True)
            (tree / "empty").mkdir()
            (tree / "a.txt").write_bytes(b"alpha")
            (tree / "sub dir/b.bin").write_bytes(data)
            (tree / "link").symlink_to(tree / "a.txt")
            total = f"2 files, {len(data) + 5} bytes."
            copy = self.remote / "some files/tree copy"
            self.assertEqual(self.cli("push", "-r", "tree", "some files/tree copy"),
                             "Pushed " + total)
            self.assertEqual((copy / "sub dir/b.bin").read_bytes(), data)
            self.assertTrue((copy / "empty").is_dir())
            self.assertFalse((copy / "link").exists())
            self.cli("push", "-r", "tree", "some files/tree copy", code=2)
            self.assertEqual(self.cli("push", "-rf", "tree", "some files/tree copy"),
                             "Pushed " + total)
            self.assertEqual(self.cli("pull", "-r", "some files/tree copy", "back"),
                             "Pulled " + total)
            self.assertEqual((self.local / "back/sub dir/b.bin").read_bytes(), data)
            self.assertEqual((self.local / "back/a.txt").read_bytes(), b"alpha")
            self.assertTrue((self.local / "back/empty").is_dir())
            self.cli("pull", "-r", "some files/note.txt", "nothing", code=2)
            self.assertFalse((self.local / "nothing").exists())
            self.cli("push", "-r", "tree", "../outside", code=2)
            self.assertFalse(list(self.local.rglob(".assh-*.part")))
            self.assertFalse(list(self.remote.rglob(".assh-*.part")))
            self.check_http(algorithm, total)

    def check_http(self, algorithm, total):
        with self.bridge() as api:
            self.assertIn(f"encryption={algorithm} ", self.http())
            self.assertEqual(self.http("cd some files"), "/some files")
            self.assertEqual(self.http("cat note.txt"), "one\r\ntwo")
            self.assertEqual(self.http("pull note.txt"), "Pulled 8 bytes.")
            self.assertEqual((self.local / "note.txt").read_bytes(), b"one\r\ntwo")
            self.assertEqual(self.http("push note.txt copy"), "Pushed 8 bytes.")
            self.assertEqual((self.remote / "some files/copy").read_bytes(), b"one\r\ntwo")
            self.http("push note.txt copy", 422)
            self.assertEqual(self.http('push -rf tree "tree two"'), "Pushed " + total)
            self.assertTrue((self.remote / "some files/tree two/sub dir/b.bin").is_file())
            self.assertEqual(self.http("pwd"), "/some files")
            api.terminate()
            log, _ = api.communicate(timeout=5)
            self.assertIn("assh> status\n", log)
            self.assertIn("assh> cd some files\n", log)


if __name__ == "__main__":
    unittest.main(verbosity=2)
