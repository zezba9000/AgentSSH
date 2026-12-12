# AgentSSH

AgentSSH is a small, SSH-style client (`assh`) and server (`asshd`) for
systems where a full SSH stack is impractical. It provides an interactive
prompt, one-shot commands, and an optional client-side HTTP API for agents.
The same command interpreter can run on a host without a POSIX shell.

**This is not the SSH wire protocol.** `ASSH/1` works between AgentSSH peers,
not with OpenSSH, PuTTY or `sshd`. It has no encryption, integrity protection,
or server identity verification. Passwords, commands, and output travel in
cleartext. Use only on loopback or an isolated, trusted network. Never reuse
a real login password or expose the service to the Internet.

## Build and test on Windows 11

Install Visual Studio or Build Tools with **Desktop development with C++**
(MSVC with C11 support and the Windows SDK). From PowerShell at the repo root:

```powershell
.\publish.bat
.\tests\smoke.ps1
```

The batch file uses the current developer environment or locates MSVC via
`vswhere` and sets up the x64 tools. It places the release executables in
`dist\` and intermediate files in `build\`. No third-party libraries are
required. The smoke test starts temporary loopback processes and checks the
CLI, authentication, file commands, command logging, and HTTP API.

## First session

Start the server in one terminal and enter a nonempty password when prompted.
By default, clients can list and read files under the directory where you
launch `asshd`:

```powershell
.\dist\asshd.exe
```

In another terminal, connect and enter the same password. The password is
not displayed as you type. No `--root` or other flag is needed.

```powershell
.\dist\assh.exe 127.0.0.1
```

At `assh>` type `ls` to list the server's working directory. For example:

```text
assh> pwd
/
assh> ls tests
smoke.ps1
assh> exit
```

To run one command and disconnect, use `.\dist\assh.exe 127.0.0.1 ls`.

The server handles **one active session at a time**. Exit the prompt before
starting another client or the HTTP bridge. Use Ctrl+C to stop the server
or bridge. For non-ASCII interactive text, use a UTF-8 terminal (`chcp 65001`).

## Options

```text
asshd [-p PORT] [--bind IPv4] [--root DIRECTORY]
assh  [-p PORT] HOST [COMMAND [ARG ...]]
assh  [-p PORT] --http HTTP_PORT HOST
```

- `-p PORT` selects the AgentSSH TCP port on either side (default `2222`).
  `HOST` is an IPv4 address or hostname. The server binds to `127.0.0.1`
  unless an explicit local IPv4 address is supplied with `--bind`.
- `--root DIRECTORY` optionally selects a different directory for `/`.
  The default is `.` (the server's working directory, not the executable's location).
- `--http HTTP_PORT` runs the client as a local JSON bridge instead of a
  terminal prompt. The HTTP port is independent of the AgentSSH port.
- `--help` prints usage. For a one-shot command, exit code `0` means success,
  `1` means a connection or handshake failure, and `2` means bad arguments
  or a rejected command.

### Passwords and automation

The server requires one shared password. Each connection authenticates once,
including the HTTP bridge. No extra password is needed per command. The
server does not save the password to disk.

For unattended use, set `ASSH_PASSWORD` in the environment of each process.
Both programs use that value instead of prompting. If the variable is unset,
they prompt only on a console; redirected input is never consumed as a
password. An empty password is rejected. A wrong password closes the
connection before any command runs. **The password travels in cleartext.**

## Portable commands

Commands are case-sensitive. `shell` and `exec` use only the built-ins below.
They do not launch `cmd.exe`, PowerShell, native programs, or scripts. There
is no expansion, redirection, or piping on the server.

- `help` — list server commands.
- `status` — report protocol version, shell type, encryption and file access.
- `shell` — start an interactive session when used as the CLI command.
  Inside a session or via HTTP, return the shell greeting.
- `exec COMMAND` — run one built-in, e.g. `exec echo hello`. The prefix is optional.
- `echo [TEXT]` — return the rest of the line as text.
- `date` — return the server's UTC time, e.g. `2026-12-11T21:00:00Z`.
- `pwd` — show the session directory, initially `/`.
- `cd [PATH]` — change the session directory; no path resets it to `/`.
- `ls [PATH]` — list the specified directory or the current one. Directories end in `/`.
- `cat PATH` — return a UTF-8 text file up to 64 KiB, not binary data.
- `exit` or `quit` — leave the interactive client locally. These are not HTTP commands.

### File example

If you started `.\dist\asshd.exe` from the repository root, try `ls`,
`cd tests`, then `cat smoke.ps1`. To start directly in the tests directory,
run `.\dist\asshd.exe --root .\tests` instead.

Paths use `/` on every platform. `/` means the exported directory, not the
host drive. `.` and `..` work within that tree. The rest of the line is the
path, so type `cd some files` without quotes at the prompt. Each new connection
starts at `/`; separate one-shot commands do not share a directory.

The Windows adapter rejects drive-qualified paths, backslashes, alternate data
streams and reparse points such as junctions. Share only a trusted, stable
tree: the checks are not an OS sandbox and do not protect against local
writers swapping files during lookup.

## Client HTTP API

With `asshd` running and no other client connected, start the bridge:

```powershell
.\dist\assh.exe --http 8080 127.0.0.1
```

The client listens only on `127.0.0.1:8080`. **Any local process can use the
connected session** while the bridge runs. There is no separate HTTP password.
All requests share the same working directory and run sequentially. The client
prints every forwarded command as `assh> COMMAND` followed by the result.

From a third terminal:

```powershell
$api = 'http://127.0.0.1:8080'
Invoke-RestMethod "$api/status"
Invoke-RestMethod "$api/command" -Method Post -ContentType 'application/json' `
    -Body '{"command":"echo hello from an agent"}'
```

- `GET /status` sends `status` to the connected server.
- `POST /command` accepts exactly one JSON field, `command`, containing any
  server command listed above. Example: `{"command":"ls /"}`.

Both endpoints return JSON. For example, the `echo` request returns:

```json
{"ok":true,"output":"hello from an agent"}
```

Responses use `200` for success, `400` for an invalid request, `422` for a
server command error, or `502` if the AgentSSH connection fails. Errors set
`ok` to `false` and put the message in `output`. Restart the bridge after a
lost connection.

Use HTTP/1.1 with `Host: 127.0.0.1:PORT` or `localhost:PORT`. POST requires
`Content-Type: application/json` and `Content-Length`. The bridge accepts one
request per connection, no chunked bodies or `Origin` headers. Use a local
API client, not browser JavaScript.

## Protocol and porting notes

`ASSH/1` is a small, synchronous TCP protocol:

1. The server sends `ASSH/1 PASSWORD`. The client sends one password line,
   then receives `ASSH/1 READY` or `ASSH/1 DENIED`. Clients reject an
   unsolicited `READY` greeting from older passwordless servers.
2. The client sends one UTF-8 command line. Lines end in LF (CRLF also
   accepted). Commands and passwords are limited to 4,096 bytes excluding
   the terminator and cannot contain control characters.
3. The server sends `OK N` or `ERR N` followed by LF and exactly `N` bytes
   of UTF-8 output, up to 65,536 bytes. There is no extra delimiter after
   the payload. Repeat from step 2 or close the connection.

`protocol.c` handles framing and validation. `commands.c` implements the
portable command set. `win32_net.c` and `win32_fs.c` implement the socket and
filesystem interfaces in `assh.h`. `http.c` is linked only into the client.
The current build targets MSVC on Windows 11. The shared C code targets C11
or earlier; GCC, Clang, classic systems and older compilers are future ports.
