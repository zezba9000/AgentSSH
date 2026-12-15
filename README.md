# AgentSSH

AgentSSH is a small, SSH-style client (`assh`) and server (`asshd`) for
systems where a full SSH stack is impractical. It provides an interactive
prompt, one-shot commands, and an optional client-side HTTP API for agents.
The same command interpreter can run on a host without a POSIX shell.

**This is not the SSH wire protocol.** `ASSH/1` works between AgentSSH peers,
not with OpenSSH, PuTTY or `sshd`. Use `--encrypt` on both programs for
password-based encryption and integrity checking. **The default is cleartext**,
including the password. **`asshd` listens on all IPv4 interfaces by default.**
Use `--bind 127.0.0.1` for local use or an isolated, trusted network for
remote access. Never reuse a login password or expose the service to the Internet.

## Build and test

The publish scripts build the client and server under `dist/`. Omit `test` for a
build only. With `test`, they check crypto reference vectors, reject altered
and replayed records, and run loopback CLI and HTTP tests with and without
encryption. No third-party libraries are required.

### Linux

Use Bash and a C11 toolchain (GCC or Clang) with target Linux libc
headers supporting `getrandom` and `renameat2` (e.g. glibc 2.28 or newer).
The smoke tests also need Python 3. Choose one script for the target CPU:

```sh
./publish_linux_x64.sh     # x86-64
./publish_linux_arm.sh     # 32-bit ARM
./publish_linux_arm64.sh   # AArch64
./publish_linux_riscv.sh   # 64-bit RISC-V
```

Native builds use `cc` and publish `dist/assh` and `dist/asshd`. Run
`./dist/asshd --bind 127.0.0.1` in one terminal and `./dist/assh 127.0.0.1` in another.
Use these paths in place of the Windows executables below.

On a different Linux CPU, the scripts default to `x86_64-linux-gnu-gcc`,
`arm-linux-gnueabihf-gcc`, `aarch64-linux-gnu-gcc`, or `riscv64-linux-gnu-gcc`,
respectively. Install the cross compiler and matching libc development files,
or set `CC` to another compiler targeting the same architecture. Cross builds
go to `dist/linux-x64/`, `dist/linux-arm/`, `dist/linux-arm64/`, or
`dist/linux-riscv64/` so they don't replace the native binaries.

Append `test` to run the suite, e.g. `./publish_linux_arm64.sh test` on
ARM64. Cross tests require a host that can execute the target binaries.
For example, with RISC-V QEMU registered through `binfmt_misc` and a static
target libc, use `LDFLAGS=-static ./publish_linux_riscv.sh test` to avoid
needing a target dynamic loader on the host.

### Windows 11 x64

Install Visual Studio or Build Tools with **Desktop development with C++**
(MSVC with C11 support and the Windows SDK). From PowerShell at the repo root:

```powershell
.\publish_windows_x64.bat test
```

The batch file uses the current developer environment (use an x64 prompt)
or locates MSVC via `vswhere` and sets up the x64 tools.

## First session

Start the server in one terminal and enter a nonempty password when prompted.
Sessions start in the directory where you launch `asshd`. By default,
authenticated clients can browse local drives, read files and create new files
with the server account's permissions. Use `--root` to limit this to one tree.

```powershell
.\dist\asshd.exe --bind 127.0.0.1
```

This example limits the server to this computer. For remote access, omit
`--bind 127.0.0.1` and connect to the server's LAN address. Use `--encrypt`
on both peers.

In another terminal, connect and enter the same password. The password is
not displayed as you type. No `--root` or other flag is needed.

```powershell
.\dist\assh.exe 127.0.0.1
```

At `assh>` type `ls` to list the server's working directory. For example:

```text
assh> pwd
E:/Dev/AgentSSH
assh> ls tests
crypto_test.c
smoke.ps1
smoke.py
assh> exit
```

To run one command and disconnect, use `.\dist\assh.exe 127.0.0.1 ls`.

The server handles **one active session at a time**. Exit the prompt before
starting another client or the HTTP bridge. Use Ctrl+C to stop the server
or bridge. For non-ASCII interactive text, use a UTF-8 terminal (`chcp 65001` on Windows).

After authentication, the server prints each valid command line to stdout
as `asshd> COMMAND` before processing it. Errors go to stderr. For example:

```text
asshd> gcc --version
asshd> cat missing.txt
asshd: File unavailable.
```

The server doesn't log handshake passwords, successful replies, or file
contents. Command arguments are visible, so don't put secrets in commands.
For transfers, the server sees only the remote path.

## Options

```text
asshd [--encrypt] [-p PORT] [--bind IPv4] [--root DIRECTORY]
assh  [--encrypt] [-p PORT] HOST [COMMAND [ARG ...]]
assh  [--encrypt] [-p PORT] --http HTTP_PORT HOST
```

- `--encrypt` requires the encrypted transport. Set it on both peers or neither.
- `-p PORT` selects the AgentSSH TCP port on either side (default `2222`).
  `HOST` is an IPv4 address or hostname.
- `--bind IPv4` selects the server's local address (default `0.0.0.0`, all
  IPv4 interfaces). Use `--bind 127.0.0.1` for loopback only.
- `--root DIRECTORY` restricts file commands to that directory and its
  descendants. Use `--root .` for the previous launch-directory-only behavior.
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
connection before any command runs.

### Optional encryption

From `dist\`, start the server in one terminal:

```powershell
.\asshd.exe --encrypt
```

In another terminal, use the same password and check the connection:

```powershell
.\assh.exe --encrypt 127.0.0.1 status
.\assh.exe --encrypt 127.0.0.1
```

`status` reports `encryption=chacha20-hmac-sha256` instead of `encryption=none`.
There is no separate key file. With `--encrypt`, the password is never sent:
both sides derive session keys locally. Commands, replies and authentication
proofs are encrypted and authenticated. If modes differ, the handshake fails
without falling back to cleartext.

This is a basic, unaudited shared-password protocol, not a replacement for
SSH or TLS. Use a long, random, dedicated password: recorded traffic allows
offline password guessing. There is no forward secrecy or independent server
identity. Record sizes and timing remain visible. Do not use the same
password in cleartext mode.

## Portable commands

Commands are case-sensitive. `shell` and `exec` use the command list below,
not the operating system's shell. There is no expansion, redirection, piping,
or fallback to arbitrary programs.

- `help` — list server commands.
- `status` — report protocol version, shell type, encryption and file access.
- `shell` — start an interactive session when used as the CLI command.
  Inside a session or via HTTP, return the shell greeting.
- `exec COMMAND` — run one supported command, e.g. `exec echo hello`. The prefix is optional.
- `echo [TEXT]` — return the rest of the line as text.
- `date` — return the server's UTC time, e.g. `2026-12-11T21:00:00Z`.
- `dotnet --info` — report the server's .NET SDK and runtime information.
- `gcc --version` — report the server's GCC version.
- `pwd` — show the session directory using forward slashes.
- `cd [PATH]` — change the session directory; no path resets it to `/`.
- `ls [PATH]` — list the specified directory or the current one. Directories end in `/`.
- `cat PATH` — return a UTF-8 text file up to 64 KiB, not binary data.
- `pull REMOTE [LOCAL]` — download a file from the server to the client.
- `push LOCAL [REMOTE]` — upload a file from the client to the server.
- `exit` or `quit` — leave the interactive client locally. These are not HTTP commands.

### Server diagnostics

`asshd` looks up `dotnet` and `gcc` in absolute directories on its own
`PATH` at startup. If a tool is missing, check the server account's `PATH`
and restart `asshd` after installing it. Keep these directories trusted.
Only the two exact options above are supported. Each request runs the tool
without `ASSH_PASSWORD`, outside the session directory, so `cd` does not
select a different SDK or executable. These are host reports even with
`--root`. Combined stdout and stderr must be UTF-8 text of at most 64 KiB.
The server stops a diagnostic after eight seconds.

### Binary file transfers

Both commands work at the `assh>` prompt, as one-shot CLI commands, and via
`POST /command`. The source comes first. If you omit the destination, the
receiver uses the source filename in its current directory. To rename a file
as you copy it, give a complete destination filename. Double-quote paths with
spaces. Backslashes in commands are literal.

```text
assh> push "local input.bin" input.bin
Pushed 8192 bytes.
assh> pull results/report.csv "local report.csv"
Pulled 1472 bytes.
```

Local paths are relative to the directory where **`assh` was launched**.
Remote paths are relative to the server session's `pwd`; `cd` changes only
that side. The server's `--root` applies to both transfer directions.
Absolute paths also work where allowed. The local path stays on the client.

Files are streamed as bytes without text conversion or the 64 KiB `cat`
limit. The parent directory must exist. Transfers create new files only;
existing files are never overwritten. A receiver stages the data in a
sibling `.assh-*.part` file and renames it only on success. On a detected
transfer error or disconnect it discards the incomplete file. These commands
copy individual files, not directories, metadata or permissions.

### Navigating Linux paths

Use `/` to separate path components. Sessions start in the server's working
directory. With `--root`, the selected directory becomes `/` and attempts to
move above it are rejected. File commands work with directories and regular
files only, and do not follow symbolic links. Use a trusted, stable tree.
Transfers require a filesystem supporting `RENAME_NOREPLACE`.

### Navigating Windows paths

`cd`, `ls`, and `cat` accept both `/` and `\` as separators. The rest of the
line is the path, so type `cd some files` without quotes at the prompt.
`cd ../` goes up one level, including above the launch directory. `cd C:\`
or `cd C:/` switches to the root of C:. `/` means the current drive root.
At a drive root, `cd ..` stays there.

Each new connection starts fresh. Use the shell or the HTTP bridge to keep
the working directory between commands. In JSON, prefer forward slashes
(`{"command":"cd C:/"}`) or escape backslashes (`{"command":"cd C:\\"}`).

With `--root`, `/` means the specified directory. Drive paths and attempts
to move above `/` are rejected. In either mode, network shares, device paths,
alternate data streams and reparse points such as junctions are unsupported.
The path checks are not an OS sandbox; use a trusted, stable tree.

## Client HTTP API

With `asshd` running and no other client connected, start the bridge:

```powershell
.\dist\assh.exe --http 8080 127.0.0.1
```

The client listens only on `127.0.0.1:8080`. **Any local process can use the
connected session** while the bridge runs. There is no separate HTTP password.
This includes initiating transfers that read or create files on the client
as the user running `assh`. Only enable the bridge on a trusted machine.
For an encrypted AgentSSH server use `.\dist\assh.exe --encrypt --http 8080 127.0.0.1`.
This protects only the connection to `asshd`; the loopback API is still HTTP.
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
- `POST /command` accepts exactly one JSON field, `command`, containing a
  command listed above. Example: `{"command":"ls /"}`.

Both endpoints return JSON. For example, the `echo` request returns:

```json
{"ok":true,"output":"hello from an agent"}
```

For transfers, HTTP carries only the command and the final status. The client
reads or writes the local file itself. No file bytes, Base64, or multipart
data pass through the HTTP API. For example, to retrieve a remote result:

```powershell
Invoke-RestMethod "$api/command" -Method Post -ContentType 'application/json' `
    -Body '{"command":"pull results/report.csv \"local report.csv\""}'
```

```json
{"ok":true,"output":"Pulled 1472 bytes."}
```

For an upload, use `{"command":"push input.bin jobs/input.bin"}`. The HTTP
request waits for completion, so set the caller's timeout accordingly.
`cat` remains a text-output command and returns its text in the JSON response.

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

1. In cleartext mode the server sends `ASSH/1 PASSWORD`. The client sends one password line,
   then receives `ASSH/1 READY` or `ASSH/1 DENIED`. Clients reject an
   unsolicited `READY` greeting from older passwordless servers.
2. The client sends one UTF-8 command line. Lines end in LF (CRLF also
   accepted). Commands and passwords are limited to 4,096 bytes excluding
   the terminator and cannot contain control characters.
3. The server sends `OK N` or `ERR N` followed by LF and exactly `N` bytes
   of UTF-8 output, up to 65,536 bytes. There is no extra delimiter after
   the payload. Repeat from step 2 or close the connection.

### Transfer framing

For `pull` and `push`, the client sends the verb followed by a space and
the remote path only. The server first returns a normal error or an `OK`
reply with payload `READY`. Only after `READY` does the sender stream chunks:
each starts with a two-byte big-endian length followed by 1–4094 raw bytes.
Length zero means EOF; `0xffff` aborts the transfer. After the terminator
the server sends a normal status reply (`Pulled N bytes.`, `Pushed N bytes.`,
or an error). The client checks the count before publishing a download.
`transfer.c` uses the same transport as text commands, including ENC1 when
enabled. File payloads never pass through the UTF-8 reply parser.

### ENC1 wire format

`--encrypt` replaces step 1 above and wraps the same command and reply bytes
from steps 2 and 3 in authenticated records. All integer fields below are
big-endian. Literal strings are ASCII without a terminating NUL.

1. The server sends `ASSH/1 ENC1\n` followed by 16 random bytes. The client
   sends 16 independent random bytes. Both values are fresh per connection.
2. Derive 32 bytes using PBKDF2-HMAC-SHA256 with 100,000 iterations, the
   UTF-8 password and salt `ASSH/1 ENC1` (no newline) followed by the server
   and client random bytes, in that order. Use the result as the HMAC-SHA256
   key for each of `client key`, `client mac`, `server key`, and `server mac`.
   Each label identifies the sender and yields one 32-byte key.
3. The client sends `ASSH/1 AUTH\n` and the server answers `ASSH/1 READY\n`,
   both inside protected records. A failed check closes the connection.
4. Each record is a 4-byte sequence number, a 2-byte payload length (1–4096),
   that many ciphertext bytes, and a 32-byte HMAC-SHA256 over the header and
   ciphertext. ChaCha20 uses counter 1 and a 12-byte nonce of eight zero
   bytes followed by the sequence number. Each direction starts at sequence
   zero, including the proof, and stops before `0xffffffff`. Verify the
   expected sequence and tag before decrypting. Lines and replies may span
   records.

`crypto.c` and `crypto.h` contain all cipher, MAC and key derivation code.
`transport.c` handles the nonce exchange and record framing. The only
platform-specific crypto requirement is `random_bytes`, implemented with
MSVC `rand_s` on Windows and `getrandom` on Linux. Ports must
provide secure random bytes or fail the handshake, never use `rand()` or a
clock seed. There is no external crypto library.

`protocol.c` handles command framing and validation. `commands.c` implements the
portable command set. `win32_*.c` and `linux_*.c` implement the platform
interfaces in `assh.h`. `http.c` is linked only into the client.
The shared C code targets C11 or earlier.
