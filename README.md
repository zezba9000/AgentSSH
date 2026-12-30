# AgentSSH

AgentSSH is a small, SSH-style client (`assh`) and server (`asshd`) for
systems where a full SSH stack is impractical. After one password login, a
person or an agent runs commands on the remote computer as if they were typed
there. It provides an interactive prompt, one-shot commands, and an optional
client-side HTTP API for agents. A small set of portable commands works the
same way on every host, including one without a POSIX shell.

**This is not the SSH wire protocol.** `ASSH/1` works between AgentSSH peers,
not with OpenSSH, PuTTY or `sshd`. Use `--encrypt` on both programs for
password-based encryption and integrity checking. **The default is cleartext**,
including the password. **`asshd` listens on all IPv4 interfaces by default.**
Use `--bind 127.0.0.1` for local use or an isolated, trusted network for
remote access. Never reuse a login password or expose the service to the Internet.

[AgentManager](#agentmanager-desktop) is the optional C# desktop manager. LAN
discovery is on by default. Router mapping is off by default.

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

### macOS

Use Bash and Apple Clang from the Xcode Command Line Tools. The smoke tests
also need Python 3. Choose one script for the target CPU:

```sh
./publish_macos_x64.sh     # x86-64
./publish_macos_arm64.sh   # Apple silicon
```

A build for this computer's own CPU uses `cc` and publishes `dist/assh` and
`dist/asshd`. Run `./dist/asshd --bind 127.0.0.1` in one terminal and
`./dist/assh 127.0.0.1` in another. A build for the other CPU goes to
`dist/macos-x64/` or `dist/macos-arm64/`. Clang selects the CPU with
`-arch`. Set `CC` to use a different compiler.

Append `test` to run the suite, e.g. `./publish_macos_arm64.sh test` on
Apple silicon. The test host must be able to run the binaries. An Apple
silicon Mac with Rosetta can run the x64 build.

macOS uses `/` paths and `/bin/sh`, and `os` reports `os=macos`. File
transfers publish with `RENAME_EXCL`. A replaced file keeps its permissions.

### Windows

Install Visual Studio or Build Tools with **Desktop development with C++**
(MSVC with C11 support and the Windows SDK). From PowerShell at the repo
root, choose one script for the target CPU:

```powershell
.\publish_windows_x64.bat     # x86-64
.\publish_windows_x86.bat     # 32-bit x86
.\publish_windows_arm64.bat   # ARM64
.\publish_windows_arm.bat     # 32-bit ARM
```

Each script uses a developer prompt that already targets that CPU, or
locates MSVC via `vswhere` and sets up the right tools itself. The x64 and
x86 compilers come with the C++ workload. The ARM targets need one more
component from the Visual Studio Installer:

- **ARM64**: the C++ ARM64 build tools.
- **32-bit ARM**: the C++ ARM build tools, which Visual Studio 2022 is the
  last version to have, and Windows SDK 10.0.22621 or older. The script picks
  that SDK itself. Windows 11 24H2 and later no longer run 32-bit ARM
  programs.

A build for this computer's own CPU publishes `dist\assh.exe` and
`dist\asshd.exe`. The others go to `dist\windows-x86\`, `dist\windows-arm64\`,
`dist\windows-arm\` or `dist\windows-x64\` so they don't replace the native
binaries.

Append `test` to run the suite, e.g. `.\publish_windows_x64.bat test`. Tests
need a computer that can run the target programs: x64 Windows also runs the
x86 build, but not the ARM ones.

## First session

Start the server in one terminal and enter a nonempty password when prompted.
Sessions start in the directory where you launch `asshd`. By default, an
authenticated client can run any command with the server account's
permissions, exactly as that user could at the server's own terminal. Use
`--no-exec` to allow only the portable file commands, or `--root` to also
limit those to one tree.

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

At `assh>` type commands for the server. For example:

```text
assh> pwd
E:\Dev\AgentSSH
assh> ls tests
crypto_test.c
smoke.ps1
smoke.py
assh> gcc --version
gcc (GCC) 15.2.0
assh> cd tests
E:\Dev\AgentSSH\tests
assh> git status --short
assh> exit
```

To run one command and disconnect, use `.\dist\assh.exe 127.0.0.1 ls`. Quote a
command that uses shell syntax so your local shell passes it on unchanged:
`./dist/assh 192.168.1.20 'make 2>&1 | tail -n 20'`.

Each client gets its own session, so several clients and the HTTP bridge can
be connected at once. A long command in one session does not hold up the
others, and each session has its own working directory. Use Ctrl+C to stop
the server or bridge. Stopping `asshd` ends its sessions.
For non-ASCII interactive text, use a UTF-8 terminal (`chcp 65001` on Windows).

After authentication, the server prints each valid command line to stdout
as `asshd> COMMAND` before processing it. Errors go to stderr. For example:

```text
asshd> gcc --version
asshd> make test
asshd: [exit 2]
asshd> pull missing.txt
asshd: Cannot open remote file.
```

The server doesn't log handshake passwords, successful replies, command
output, or file contents. For a failed host command it logs only the exit
status. Command arguments are visible, so don't put secrets in commands.
For transfers, the server sees only the remote path.

## Options

```text
asshd [--encrypt] [-p PORT] [--bind IPv4] [--root DIRECTORY] [--no-exec] [--no-discovery] [--nat]
assh  HOST [--encrypt] [-p PORT] [COMMAND [ARG ...]]
assh  HOST [--encrypt] [-p PORT] --http HTTP_PORT
```

- For `assh`, `HOST` always comes first, followed by any options and then the
  command. Everything from the first word that is not an option belongs to the
  remote command, so `assh 192.168.1.20 --encrypt ls -la` sends `ls -la`.
  A command that itself starts with `-` needs the `exec` prefix.

- `--encrypt` requires the encrypted transport. Set it on both peers or neither.
- `-p PORT` selects the AgentSSH TCP port on either side (default `2222`).
  `HOST` is an IPv4 address or hostname.
- `--bind IPv4` selects the server's local address (default `0.0.0.0`, all
  IPv4 interfaces). Use `--bind 127.0.0.1` for loopback only.
- `--no-discovery` disables the UDP 2222 LAN responder. See [discovery](#lan-discovery-and-nat).
- `--nat` requests an exact TCP port mapping at startup. Failure is fatal.
- `--no-exec` turns off host commands. Clients keep the portable commands
  and file transfers. `status` reports `exec=off`.
- `--root DIRECTORY` restricts file commands to that directory and its
  descendants, and implies `--no-exec` because a host command could leave it.
  Use `--root .` for the previous launch-directory-only behavior.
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

### Reconnecting

After a successful startup, the shell and HTTP bridge wait five seconds
after detecting a disconnect, then try to log in again. Each failed attempt
starts another five-second wait. TCP keepalives help detect silent outages,
which can take longer to notice than a closed socket. The client reuses the
host, port, password and encryption setting. In cleartext mode every login
sends the password in cleartext. Stop the client if the destination changes.
Initial connection failures and one-shot commands still exit without retries.

**An interrupted command or transfer is never replayed.** It may already
have changed something on the server. Check the result before repeating it
manually. The interactive shell starts in the server's starting directory
after reconnecting. Use `pwd` to check it. The HTTP bridge retains its shared
directory and synchronizes it when the next request arrives.

### Optional encryption

From `dist\`, start the server in one terminal:

```powershell
.\asshd.exe --encrypt
```

In another terminal, use the same password and check the connection:

```powershell
.\assh.exe 127.0.0.1 --encrypt status
.\assh.exe 127.0.0.1 --encrypt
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

## Commands

The server handles a few portable commands itself, so they work the same on
every platform and with `--root` or `--no-exec`. Everything else is a host
command. Commands are case-sensitive.

- `help` — list server commands.
- `status` — report protocol version, encryption, file access and `exec=on` or `exec=off`.
- `os` — describe the server's operating system. See [Asking which system the server runs](#asking-which-system-the-server-runs).
- `shell` — start an interactive session when used as the CLI command.
  Inside a session or via HTTP, return the shell greeting.
- `exec COMMAND` — run a command. The prefix is optional: `exec make` and `make` are the same.
- `echo [TEXT]` — return the rest of the line as text.
- `date` — return the server's UTC time, e.g. `2026-12-11T21:00:00Z`.
- `pwd` — show the session directory, written the way the server's system
  writes paths: `/home/me` on Linux, `/Users/me` on macOS, `C:\Users\me` on Windows.
- `cd [PATH]` — change the session directory and show it; no path goes to the
  root. `cd ..` goes up one level on every system.
- `ls [PATH]` — list the specified directory or the current one, one name per
  line. A directory ends in `/` on every system.
- `cat PATH` — return a UTF-8 text file up to 64 KiB, not binary data.
- `pull [-f] [-r] REMOTE [LOCAL]` — download a file from the server to the client.
- `push [-f] [-r] LOCAL [REMOTE]` — upload a file from the client to the server.
  `-f` replaces existing files and `-r` copies a directory.
- `exit` or `quit` — leave the interactive client locally. These are not HTTP commands.

### Host commands

Any other command line runs in the server's own shell: `/bin/sh -c` on Linux
and macOS, and `cmd.exe /C` on Windows. Pipes, redirection, quoting, variables and
`&&` work as they do at that computer's terminal:

```text
assh> gcc --version
assh> dotnet --info
assh> git log --oneline | head -n 5
assh> cd build && make 2>&1 | tail -n 20
assh> powershell -NoProfile -Command "Get-Process | Select-Object -First 5"
```

- **Rights and environment.** A command runs as the account that started
  `asshd`, with that process's environment and `PATH`, minus `ASSH_PASSWORD`.
  Start `asshd` from a terminal where the tools you need already work.
- **Directory.** A command starts in the session directory. Use `cd PATH` on
  its own line to move the session. It follows links, and accepts quotes, `~`
  on Linux and macOS, and `%VARIABLES%` on Windows. A `cd` inside a longer command line,
  such as `cd build && make`, applies to that line only. Variables set by one
  command are not kept for the next.
- **Output.** stdout and stderr are combined in order and sent while the
  command runs. The prompt and the one-shot CLI print it as it arrives, with
  no size limit. Bytes that are not UTF-8 text are shown as `?`. For HTTP see
  [Client HTTP API](#client-http-api).
- **Exit status.** Status 0 is success. Otherwise the command ends with the
  error `[exit N]`. The CLI prints it on stderr after the output and returns
  `2`. HTTP returns `422`.
- **Quotes on Windows.** `cmd.exe` knows only double quotes. Text in single
  quotes is not protected, so `powershell -Command 'a | b'` pipes into `b`.
  Inside a double-quoted argument, write an inner quote as `\"`. The server
  keeps `cmd.exe` from acting on `|`, `&`, `<`, `>`, `(`, `)` and `^` between
  two of them, so this works as written:
  `powershell -Command "Get-Content app.log | Select-String \"error|fail\""`.
  A quoted path that ends in a backslash, such as `dir "C:\some dir\"`, is
  still read as a path.
- **No terminal.** Input is empty and there is no console, so a program that
  prompts or draws a full-screen interface fails or exits at once. Use each
  tool's non-interactive options.
- **Running time.** There is no time limit; the session waits for the
  command to end. Closing the client (Ctrl+C) stops a running command and
  the programs it started.
- **Background programs.** Send their output somewhere other than the reply,
  e.g. `nohup ./server > server.log 2>&1 &` or
  `start "" /b server.exe > server.log 2>&1`. They keep running after the
  command returns and after you disconnect. On Linux and macOS, a background
  program that still writes to the reply holds the session until it exits.
- **Portable names come first.** `ls`, `cat` and `cd` first try the rest of
  the line as one path. If that is not an existing path, the line goes to the
  host shell, so `ls -la` and `cat a.txt b.txt` work on Linux and macOS. `echo` goes to
  the host shell when the text contains shell syntax such as `$`, `>`, `|`,
  `%` or quotes. Use the full name, e.g. `/bin/ls`, to skip the portable
  command. Windows has no `ls` or `cat` program; use `dir` and `type` for
  their options.

With `--no-exec` or `--root`, only the portable commands are available, with
no expansion, redirection or piping, and any other command is rejected.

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
limit. The parent directory must exist. A receiver stages the data in a
sibling `.assh-*.part` file and renames it only on success. On a detected
transfer error or disconnect it discards the incomplete file, and with `-f`
the previous file stays as it was. Timestamps and ownership are not copied.

Reading a file does not lock it. `pull`, `cat` and the local side of `push`
work on a file that another program has open for writing, such as a log, and
that program can keep writing, rename or delete the file meanwhile. The copy
holds what was in the file as it was read.

Options come before the paths and can be combined, e.g. `push -rf build`:

- **`-f` replaces.** Without it a transfer only creates new files and fails
  if the destination exists. With it an existing regular file is replaced,
  never a directory. On Linux and macOS the replaced file keeps its permissions.
- **`-r` copies a directory** with everything below it, including empty
  directories. The destination is the new directory itself: `push -r build
  backup/build`. It may already exist. Files that are already there make the
  copy fail unless you add `-f`, and files that exist only at the
  destination are left alone. Links and special files are skipped.

```text
assh> push -r build
Pushed 42 files, 1830211 bytes.
assh> pull -rf logs "old logs"
Pulled 7 files, 90412 bytes.
```

A directory copy stops at the first file that fails and names it. The files
copied before it stay. Both options need an `asshd` that reports
`transfers=pull,push,replace,tree` in `status`.

### Asking which system the server runs

Paths and host commands belong to the server's own system, and AgentSSH does
not translate them. `os` tells a client what it is talking to before it
forms either:

```text
assh> os
os=windows
name=Windows 11
version=10.0.26100
arch=x64
shell=cmd.exe
separator=\
```

Each line is `name=value`, and a value can contain spaces. `os` is the kind
of system (`linux`, `macos`, or `windows`), `name` and `version` identify the
installation (on Linux the distribution and the kernel release), `arch` is
the processor, `shell` is the program that runs host commands, and
`separator` is the character between the parts of a path. `os` also works
with `--root` and `--no-exec`.

The portable commands are enough to move around any server without knowing
its notation: `pwd`, `cd NAME`, `cd ..` and `ls` behave the same everywhere,
and a path shown by `pwd` or `cd` can be given back to `cd`, `ls`, `cat`,
`pull` and `push` as it is.

### Navigating Linux paths

Use `/` to separate path components. Sessions start in the server's working
directory. With `--root`, the selected directory becomes `/` and attempts to
move above it are rejected. The portable file commands and transfers work
with directories and regular files only, and do not follow symbolic links.
Without `--root` or `--no-exec`, `cd` through a link moves the session to
the directory it points to. Use a trusted, stable tree.
Transfers require a filesystem supporting `RENAME_NOREPLACE` on Linux or
`RENAME_EXCL` on macOS.

### Navigating Windows paths

The server shows Windows paths as Windows writes them, such as
`C:\Users\me`, so they can be used in host commands like `dir` and `type`.
`cd`, `ls`, `cat`, `pull` and `push` accept `/` as a separator too, as most of
Windows does. The rest of the line is the path, so type `cd some files`
without quotes at the prompt. `cd ..\` goes up one level, including above the
launch directory. `cd C:\` or `cd C:/` switches to the root of C:. `\` or `/`
alone means the current drive root. At a drive root, `cd ..` stays there.

Each new connection starts fresh. Use the shell or the HTTP bridge to keep
the working directory between commands. In JSON a backslash is written
twice, in requests and in replies: `{"command":"cd C:\\Users"}` returns
`{"ok":true,"output":"C:\\Users"}`. A JSON library does this for you.

With `--root`, `\` means the specified directory. Drive paths and attempts
to move above it are rejected. In either mode, the portable file commands
and transfers do not support network shares, device paths, alternate data
streams or reparse points such as junctions. Without `--root` or `--no-exec`,
`cd` can still enter a junction or a `%VARIABLE%` path on a local drive, and
host commands such as `dir` and `type` work there.
The path checks are not an OS sandbox; use a trusted, stable tree.

## AgentManager desktop

AgentManager uses Avalonia and .NET 10. Its separate publishing scripts build
the native programs for the current machine, then put the framework-dependent
desktop app and a copy of `assh` in `dist/AgentManager/`. The native builds
remain independent of .NET. Run from the repository root with the .NET SDK
and the native build tools installed.

| Platform | Publish | Launch |
| --- | --- | --- |
| Windows | `.\AgentManager\publish_windows.bat` | `.\dist\AgentManager\AgentManager.exe` |
| Linux or macOS | `bash AgentManager/publish_unix.sh` | `./dist/AgentManager/AgentManager` |

For development, build the native pair first, then use
`dotnet run --project AgentManager/AgentManager`. AgentManager looks beside itself
for the client, then in the checkout's `dist/`. It never searches PATH.
`dotnet run --project AgentManager/AgentManager.Tests` runs loopback tests with
the native pair. Leave UDP 2222 on loopback available for those tests.

1. Start each server with its own listening port and the same password and
   encryption mode for the group. Enable **Broadcast** on AgentManager.
   It probes each active IPv4 LAN every five seconds. Check device names,
   addresses and encryption modes before supplying credentials.
2. In **Devices**, set **HTTP start** (8082 by default) and select a row to edit
   its HTTP port. Existing assignments survive range changes. The **HTTP port**
   field beside **HTTP** sets the manager's directory port (8080). The two service ports
   and device HTTP ports must be unique. **Delete** removes one row and
   **Clear** requires confirmation. Deleted LAN entries stay suppressed until
   Broadcast is toggled or AgentManager restarts. Losing contact never removes a row.
3. Each device starts with **Enable** checked. Uncheck it to keep the row
   without launching its client or opening its tab. If all rows are disabled,
   **Start** runs only the directory API and skips the password prompt.
4. **Save** writes the device list, including **Enable**, **Use Remote IP**,
   HTTP ports and **HTTP start**, to a JSON file. **Load** adds new devices and
   updates matches by origin (LAN or remote), system name and TCP port. Other
   rows stay in place. Invalid lists, duplicate devices or conflicting ports
   leave the list unchanged.
5. Set **Encrypt** to match the servers. **Start** passes one password to the
   individual clients through their private process environments. A mismatch
   with a device's advertised encryption mode is reported in that tab.
   Interactive tabs accept single-line commands and Up/Down history.
   **HTTP** launches each client with `--http` and makes its tab read-only.
   Commands, streamed output and replies appear there as the bridge prints them.
6. Click the refresh arrow on a device tab to stop that client's current work
   and launch a fresh client immediately. The tab keeps its output and history.
   Other devices continue running. AgentManager keeps the password in memory
   for these restarts until **Stop**. To change credentials, stop and start again.
7. Device settings lock while running. Devices discovered later wait for the
   next Start. **Stop** closes the device tabs, managed clients and directory API.
   AgentManager saves devices, ports and options to `AgentManager/settings.json`
   under the user's local application data folder on exit. Passwords and
   console history are never included.

### Directory API

Start enables a read-only loopback API independently of the HTTP checkbox.
Use HTTP/1.1 with a matching localhost or 127.0.0.1 Host header and no Origin.
The listener returns JSON and closes the connection after one request.

- `GET http://127.0.0.1:8080/status` reports running state, HTTP and encryption
  settings, device count and connected count.
- `GET http://127.0.0.1:8080/devices` returns a `devices` array with system
  details, local and remote IP, per-device `enabled`, `useRemote` and `targetIp`,
  port, last report, NAT and encryption
  flags, session state and HTTP assignment. While a device is `Reconnecting`,
  `connected` is false, `httpUrl` is null and console input is disabled.
  Use the individual [client API](#client-http-api) for commands.

### LAN discovery and NAT

Discovery uses UDP 2222 even when `-p` changes the TCP port. A query is
`ASSH-DISCOVER/1 ` followed by 32 uppercase hexadecimal digits. The unicast
reply is a tab-separated UTF-8 datagram containing `ASSH-DEVICE/1`, the
challenge, local IPv4, port, encryption and NAT flags (0 or 1), RAM bytes,
system name, OS, CPU and GPU. Zero RAM means unknown. Hardware detection is
best effort. Linux may report a PCI ID. A device is keyed by system name and
port within its local or imported list. Use unique names or ports.

Reports are unauthenticated and disclose hardware information to LAN peers.
The responder checks that the sender is on a directly connected subnet and
respects the listener address. Use `--no-discovery` on untrusted networks.
A UDP bind failure warns without preventing normal TCP startup.

Only the server operator can request `--nat`. The listener tries NAT-PMP and
UPnP IGD on the default IPv4 gateway. It requests a finite lease, renews it
while running and attempts removal on graceful shutdown. Press Ctrl+C to
stop the listener and remove its mapping. The server reports whether the
router confirmed removal. A router assigning
a different port causes cleanup and startup failure. Routers restricted to
permanent mappings may fail. Choose different `-p` values for machines sharing
a gateway. Loopback binding cannot be mapped. No HTTP or discovery port is
forwarded. Test scripts simulate router replies without creating mappings.

**Exposure warning.** Forwarding can make the server account's command and
file access reachable outside the LAN. Cleartext mode also transmits the
password in the clear. Prefer an isolated network or VPN. Neither an accepted
mapping nor a reported public IP guarantees reachability through firewalls,
carrier NAT or multiple routers.

### Remote Share and Remote Connect

AgentManager asks the router for its public IPv4 address on startup, falling
back to an HTTPS request to `api.ipify.org`. The result supplies the remote
address of locally discovered devices.

**Remote Share** asks for a separate sharing password and uses NATUtils to
map only its own TCP listener (8081 by default). **Stop Sharing** or closing
AgentManager releases that mapping. The server's own mappings are independent.
Sharing pauses Broadcast and disables Remote Connect and device editing.
Stopping the share resumes Broadcast if it was checked.
Use **Copy address** beside the active share to copy the public IP and port
as a single address, such as `203.0.113.10:8081`. Paste it into **Remote Connect**
and enter the sharing password separately. Host names and `tcp://host:port`
are also accepted. Omitting the port uses the configured share port.
Imported rows get local HTTP port assignments and are excluded from subsequent
shares. **Use Remote IP** defaults on for imported devices and off for LAN
devices. Change it on individual rows before Start to mix public and local
addresses. Both use the same TCP port. Each choice survives rediscovery,
repeated imports and restarts. Share never relays commands or supplies login credentials.

The basic AHD1 exchange uses a per-share random salt, PBKDF2-HMAC-SHA256
(600,000 iterations), two fresh challenges, an HMAC-SHA512 client proof
and a single AES-256-GCM encrypted JSON response of at most 1 MiB. Use a long,
random, dedicated password. This custom exchange is unaudited, has no forward
secrecy and recorded proofs permit offline password guessing.

## Client HTTP API

With `asshd` running, start the bridge:

```powershell
.\dist\assh.exe 127.0.0.1 --http 8080
```

The client listens only on `127.0.0.1:8080`. **Any local process can use the
connected session** while the bridge runs. There is no separate HTTP password.
This includes initiating transfers that read or create files on the client
as the user running `assh`. Only enable the bridge on a trusted machine.
For an encrypted AgentSSH server use `.\dist\assh.exe 127.0.0.1 --encrypt --http 8080`.
This protects only the connection to `asshd`; the loopback API is still HTTP.
The client prints every forwarded command as `assh> COMMAND` followed by its
output.

From a third terminal:

```powershell
$api = 'http://127.0.0.1:8080'
Invoke-RestMethod "$api/status"
Invoke-RestMethod "$api/command" -Method Post -ContentType 'application/json' `
    -Body '{"command":"echo hello from an agent"}'
```

- `GET /status` sends `status` to the connected server.
- `POST /command` accepts exactly one JSON field, `command`, containing a
  portable or host command. Examples: `{"command":"ls /"}` and
  `{"command":"git status --short"}`. The reply arrives when the command ends.
- `POST /stream` accepts the same body and reports output while the command
  runs.

`GET /status` and `POST /command` return one JSON object. For example, the
`echo` request returns:

```json
{"ok":true,"output":"hello from an agent"}
```

A host command's reply holds 64 KiB of output. Longer output keeps the end
and starts with `[earlier output truncated]`. A failed command returns its
output followed by `[exit N]` on the last line. Use `POST /stream` to get all
of the output.

### Output while a command runs

`POST /stream` answers `200` with `Content-Type: application/x-ndjson` and
chunked transfer encoding: one JSON object per line, sent as soon as the
server produces output. Lines with only `output` carry the next piece of
text. The last line has `ok` and ends the response:

```powershell
'{"command":"ping -n 3 127.0.0.1"}' |
    curl.exe -s -N -H 'Content-Type: application/json' -d '@-' "$api/stream"
```

```json
{"output":"\r\nPinging 127.0.0.1 with 32 bytes of data:\r\nReply from 127.0.0.1: bytes=32 time<1ms TTL=128\r\n"}
{"output":"Reply from 127.0.0.1: bytes=32 time<1ms TTL=128\r\n"}
{"ok":true,"output":""}
```

`Invoke-RestMethod` waits for the whole response, so use `curl.exe -N` or an
HTTP client that reads the response line by line. On Linux:
`curl -sN -H 'Content-Type: application/json' -d '{"command":"make"}' http://127.0.0.1:8080/stream`.

Join the `output` pieces in order to get the complete text, with no size
limit. A piece can end in the middle of a line. For a failed command the last
line is `{"ok":false,"output":"[exit N]"}`. A portable command or a transfer
sends only the last line, with its whole reply in `output`. An invalid
request gets a normal `400` JSON reply instead of a stream.

### Several requests at once

Up to 16 requests can run at the same time. Each one uses its own AgentSSH
session, which the bridge opens when needed and keeps for later requests, so
a ten-minute build does not hold up a `status` or a `cat`. With all 16 busy,
a new request gets `503`.

- **One working directory.** Every request starts in the bridge's current
  directory, as if all of them were typed at one prompt. A request that is
  only a `cd` moves it for the requests that start afterwards. A command that
  is already running stays where it started.
- **Stopping a command.** Close the HTTP connection. The bridge closes that
  request's session, which stops the command and the programs it started.
- **Transfers.** File bytes move through the bridge process itself. Other
  requests keep running during a transfer, but a second transfer that starts
  meanwhile finishes before the first one continues.
- **Server log.** To follow the directory, the bridge also sends its own
  `pwd` and `cd` commands, which appear in the `asshd` log.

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

For an upload, use `{"command":"push input.bin jobs/input.bin"}`, and for a
directory `{"command":"push -rf build"}`. A `POST /command` request waits for
a transfer or a host command to complete, so set the caller's timeout
accordingly. `cat` remains a text-output command and returns its text in the
JSON response.

Responses use `200` for success, `400` for an invalid request, `422` for a
server command error, `502` if the AgentSSH connection fails, or `503` when
16 requests are already running or the bridge is reconnecting. Errors set
`ok` to `false` and put the message in `output`. A stream that already started
ends with an error event if its session fails. Healthy sessions stay available.
If the last session is lost, the bridge keeps its HTTP port open, rejects new
commands during recovery and [reconnects](#reconnecting) one session.
Additional sessions open on demand.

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
3. For a host command the server first sends its output as it is produced:
   zero or more frames of `OUT N`, LF and exactly `N` bytes of UTF-8 text
   (1–4,096). Portable commands send no `OUT` frames.
4. The server sends `OK N` or `ERR N` followed by LF and exactly `N` bytes
   of UTF-8 output, up to 65,536 bytes. There is no extra delimiter after
   the payload. After `OUT` frames this reply is empty or `[exit N]`.
   Repeat from step 2 or close the connection.

A server whose `status` has `output=stream` sends `OUT` frames. A client from
before they existed cannot read them, so update `assh` together with `asshd`.
A current client works with either kind of server.

The server serves each connection in its own process: Linux and macOS fork, and
on Windows the listener starts another `asshd.exe` and hands it the socket and
the password through a private pipe. Neither side uses threads. The HTTP
bridge is one `select`/`poll` loop over its HTTP clients and server sessions.

### Transfer framing

For `pull` and `push`, the client sends the verb followed by a space and
the remote path only. `push -f PATH` replaces an existing file. Two more
forms move no file data and return a normal reply: `push -d PATH` makes a
directory and `pull -l PATH` lists one in the `ls` format. A directory copy
is a series of these requests made by the client. A path that starts with
`-` is sent as `./-name`.

For a file, the server first returns a normal error or an `OK`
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
MSVC `rand_s` on Windows, `getrandom` on Linux, and `getentropy` on macOS. Ports must
provide secure random bytes or fail the handshake, never use `rand()` or a
clock seed. There is no external crypto library.

`protocol.c` handles command framing and validation. `commands.c` implements the
portable command set and passes other lines to `host_exec`. `win32_*.c`
implements the Windows interfaces in `assh.h`. `linux_*.c` implements them for
Linux and macOS. `*_exec.c` holds the host shell adapter. A port without a shell can return an error from
`host_exec` and keep the portable commands. A port without processes returns
0 from `host_session` and serves one client at a time. `http.c` is linked
only into the client and needs `net_wait` (`select` or `poll`).
The shared C code targets C11 or earlier.
