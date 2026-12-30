# AGENTS.md — AgentSSH

## Project Overview

**AgentSSH** (`assh`) is an ultra-portable SSH subset designed for:

- Classic Mac / embedded systems with very old compilers that cannot run modern OpenSSH.
- Environments where a minimal, less-secure SSH-compatible protocol is acceptable (e.g., internal agent tooling, controlled networks, legacy hardware).
- AI agent use-cases that may later benefit from non-standard extensions (to be defined).

The shared C code targets C11 or earlier. Supported builds are Windows x64, x86, ARM64 and ARM with **MSVC**, Linux x64, ARM, ARM64 and RISC-V 64 with **Clang** or **GCC**, and macOS x64 and ARM64 with **Clang**.

### Naming

- Client binary: `assh` (Unix) / `assh.exe` (Windows)
- Server binary: `asshd` / `asshd.exe`

## Goals

1. **Portability first** — code must compile on old and new toolchains. Prefer C11 or earlier. Avoid VLA, complex designated initializers, and other features that break on older MSVC / GCC.
2. **Minimal protocol subset** — implement only what is required for basic interactive and command execution. Full RFC 4251–4254 compliance is *not* a goal.
3. **Platform-agnostic command interface** — the client can send high-level “commands” that the server interprets. These commands must work even on non-POSIX systems (Windows, classic Mac, etc.).
4. **Native adapters** — keep Win32 and POSIX APIs behind the platform interfaces in `assh.h`. macOS shares the POSIX adapters with Linux.
5. **AI-agent friendly** — leave clear extension points for future non-standard agent-oriented commands. The client additionally exposes an HTTP REST JSON API so agents can drive it remotely (commands appear in the terminal as if typed by the user).

## Authentication

The server requires a single nonempty shared password. Both programs use `ASSH_PASSWORD` or prompt without echo on a console. Authenticate once per connection before accepting commands. There is no passwordless mode, user database, or public-key authentication.

After login, `ls`, `cd`, and `cat` work without special configuration. Sessions start in the server's working directory and can navigate local drives by default. Only an explicit `--root` limits navigation to one tree with a virtual root.

## Native paths

Every server uses its own system's path notation: `/home/me` on Linux, `/Users/me` on macOS, `C:\Users\me` on Windows, and whatever a future retro port's system uses. Do not emulate another system's paths. A translated path cannot be pasted into a host command, and a notation such as POSIX cannot express every system's volumes and names.

- The platform filesystem adapter (`fs_resolve` and friends) owns the notation. Code outside the adapter passes a session path on whole and never splits or joins it. It asks the adapter instead, e.g. `fs_child` for an entry of a directory. The client cannot ask the server's adapter, so for a remote path `paths` and `join` in `transfer.c` treat `/` and `\` as separators and join a child name with `/`, which both current servers accept. A port whose system does not must change those two functions.
- The portable commands are the generic way to navigate: `pwd`, `cd NAME`, `cd ..`, `cd` with no path for the root, and `ls`. A path that `pwd` or `cd` returns is valid input to `cd`, `ls`, `cat`, `pull` and `push`. The `ls` listing is one name per line with `/` after a directory on every host. That is a listing format, not a path, and `pull -r` relies on it.
- `pull` and `push` take native paths on both sides.
- Windows also accepts `/` as a separator in typed paths because Windows itself does. That is not a promise for other ports.
- The built-in `os` command (`host_os` in the exec adapters, format `OS_FORMAT` in `assh.h`) tells a client which system, shell and separator it is talking to. Add a line there when a client needs to know more about the host.

## Remote command execution

This is the main purpose of AgentSSH: after the password login, the client (a person or an agent) runs commands on the server as if they were typed at that computer. The user owns both machines and has authenticated, so the server gives the session the same access as the account running `asshd`. Do not restrict this to an allowlist of programs.

- Any line that is not a portable command runs through `host_exec` in the host's own shell (`/bin/sh -c`, `cmd.exe /C`), starting in the session directory. Combined stdout and stderr are sent while the command runs, as `OUT` frames before the final reply. A nonzero exit is an `ERR` reply of `[exit N]`.
- On Windows the line reaches `cmd.exe` as typed, with one exception: `shield_inner_quotes` in `win32_exec.c` escapes cmd operators that lie between `\"` inner quotes of a quoted argument, so a PowerShell or Python one-liner arrives as written. It leaves a line alone when a `\"` could end a path (`dir "C:\dir\" & echo done`). Keep both cases in the Windows smoke suite.
- Portable commands (`help`, `status`, `os`, `echo`, `date`, `pwd`, `cd`, `ls`, `cat`, `pull`, `push`) stay built in so they work on every host. `ls`, `cat` and `cd` fall back to the host shell when their argument is not an existing path, and `echo` when its text has shell syntax.
- `cd` on its own line is the only state kept between commands. There is no terminal, input, or time limit. A client disconnect terminates the running command.
- `--no-exec` turns host commands off. `--root` implies it, since a host command could leave the tree.
- Never pass `ASSH_PASSWORD` to a child process.

## Sessions without threads

Old targets have no threads, so do not add any. Concurrency comes from processes and one event loop:

- The server serves each client in its own process through `host_session`: Linux and macOS fork, and the Windows listener starts another `asshd.exe` with the internal `--session` option and hands it the socket and password through a private pipe. A port without processes returns 0 and serves one client at a time.
- The HTTP bridge is a single `select`/`poll` loop (`pump` in `http.c`, `net_wait` in the platform code) over its HTTP clients and up to 16 server sessions, one for each running request.
- Established shell and HTTP clients watch idle sockets and retry lost connections after five seconds with the original login settings. Keep healthy HTTP sessions available. Never replay interrupted commands or transfers. Initial startup failures and one-shot commands still exit.
- `OUT` frames are not negotiated: a server with `output=stream` in `status` always sends them, so the client and server are updated together. Add new abilities to the `status` line so a client can check before using them, as `pull`/`push` do for `replace,tree`.

## Encryption

Encryption is optional. `--encrypt` on both peers selects ENC1, which derives
session keys from the existing password and fresh randomness. The default
remains cleartext for compatibility. Never silently downgrade between modes.

Keep the ChaCha20, HMAC-SHA256 and PBKDF2 implementation in portable, in-tree
C (`crypto.c` / `crypto.h`). Only the secure random byte source is platform
specific. See README.md for the wire format and limitations. The local HTTP
bridge remains loopback-only HTTP. Run the platform publish script with
`test` to check crypto vectors and both transport modes.

## HTTP REST API (Client-side)

The **client** (not the server) may expose an HTTP server that AI agents can use to send commands via a RESTful JSON API. The client does **not** have the same strict portability constraints as the server/protocol code.

When the client receives a command event over HTTP, it must log the command to the console/terminal output exactly as if the user had typed it interactively. This keeps the local user informed of agent-driven activity.

`GET /status`, `POST /command` and `POST /stream` use the bridge's
authenticated sessions. Requests run at the same time, each on its own
session, and all start in one shared working directory that a `cd` request
moves. `POST /command` replies when the command ends, with the newest 64 KiB
of output. `POST /stream` sends output as NDJSON lines while it runs. An HTTP
client that disconnects stops its command. For
`pull` and `push`, HTTP carries only the command and the final status, never
the file. The client handles its own local file and streams bytes over the
AgentSSH connection. Keep these requirements:
- RESTful + JSON
- Commands arriving this way appear in the terminal log as user-typed input
- This feature lives only on the client side

## AgentManager, discovery and router mappings

- Keep AgentManager and its bundled NATUtils in C# with Avalonia. Keep all
  AgentSSH runtime code in portable C with OS adapters. The desktop app
  launches the adjacent native `assh`, falling back only to the checkout's
  `dist/`. The native publishing scripts have no .NET dependency.
- The listener handles UDP 2222 discovery by default in its existing event
  loop. `--no-discovery` disables it. Discovery is unauthenticated metadata
  only. Preserve the source address and subnet checks and never send passwords.
- Only `asshd --nat` manages its own exact TCP port mapping. Fail startup
  on any mismatch, renew the lease and release on shutdown, including Ctrl+C.
  Keep router I/O in the listener, outside signal handlers. Never add a
  remote mapping command. AgentManager maps only Remote Share via NATUtils.
- Keep the directory API (8080) and individual HTTP bridges (8082 onward)
  loopback-only. HTTP tabs show native stdout/stderr without input.
  Interactive tabs use redirected stdin. One masked password applies to all
  clients at Start. Never persist passwords. Remote Share (8081) uses its
  own password and exports only local device reports.
- Refresh on a device tab restarts only its client using the approved target.
  Wait for the old process to exit before reusing its HTTP port. Stop must
  cancel retries and release the in-memory password.
- Device identity is system name and TCP port within each origin. Preserve
  edited HTTP ports and offline entries. Only Delete or confirmed Clear removes
  rows. Keep settings locked while running. Use Remote IP belongs to each device
  and defaults on for imported devices only. Preserve overrides on refresh.
  Enable defaults on. Skip disabled devices at Start and retain them in the
  directory. Merge JSON device lists by identity after validating the full
  result. Keep passwords, console contents and session state out of saved lists.
  Pause discovery and lock imports and device edits during Remote Share.
- Run the platform publish script with `test` for native smoke, crypto and
  simulated router tests. Then run `dotnet run --project AgentManager/AgentManager.Tests`.
  Publish the desktop separately with `AgentManager\publish_windows.bat` or
  `bash AgentManager/publish_unix.sh`. See README.md for the two wire formats.

## Non-Goals (for now)

- Full cryptographic security equivalent to modern OpenSSH.
- Public-key or multi-user authentication.
- Support for every SSH channel type or subsystem.
- POSIX emulation on Windows.
- Support for compilers older than those that can handle C11 (planned for later).
- External crypto libraries or a full SSH/TLS implementation.

## Architecture Notes

- Entry points are `main_client.c` and `main_server.c`.
- Keep protocol code separate from platform code (`win32_*.c` / `linux_*.c`). macOS is built from the `linux_*.c` adapters.
- Command execution should go through an abstract interface so the same high-level commands work on Windows and (future) non-POSIX targets.
- Host commands go through `host_exec` / `host_chdir` in `linux_exec.c` (Linux and macOS) and `win32_exec.c`. Shared output handling (`exec_stream`, `exec_finish`) lives in `commands.c`. A port without a shell can return an error from `host_exec`.
- Transfers live in `transfer.c`. `-f` replaces a regular file and `-r` copies a directory. The client drives a directory copy with one request per file or directory (`push -d`, `pull -l`), so the server stays simple.
- `asshd` logs authenticated commands and errors, not handshake input, successful replies, command output or file contents. For a failed host command it logs only the `[exit N]` line.
- Prefer simple, explicit state machines over heavy frameworks.

### Suggested high-level command model (initial)

Client → Server examples (exact wire format TBD):

- `exec <command>` — run a command on the host and return its output (the prefix is optional)
- `shell` — interactive shell (if supported on platform)
- `status` — query agent/server capabilities
- `os` — describe the server's operating system, shell and path separator
- `pull [-f] [-r] REMOTE [LOCAL]` and `push [-f] [-r] LOCAL [REMOTE]` — binary transfers of files and directories, to new files unless `-f` is given, respecting the server's `--root`
- Future: `capability`, agent-specific verbs

The server must understand these even when the underlying OS is not POSIX.

## Build & Tooling

- Windows: `publish_windows_<target>.bat test` for `x64`, `x86`, `arm64` or `arm` (MSVC and Windows SDK, PowerShell smoke tests). Keep the shared build in `scripts\publish_windows.bat`. Builds for another CPU use `dist\windows-<target>\`, and tests need a host able to run the target binaries.
- Linux: `./publish_linux_<target>.sh test` for `x64`, `arm`, `arm64` or `riscv` (RV64). Keep the shared build in `scripts/publish_linux.sh`. Tests require Python 3 and a host able to run the target binaries.
- macOS: `./publish_macos_<target>.sh test` for `x64` or `arm64`. Keep the shared build in `scripts/publish_macos.sh`. Apple Clang selects the CPU with `-arch`. Tests require Python 3 and a host able to run the target binaries. An Apple silicon Mac with Rosetta can run the x64 build.
- Native builds publish the client and server in `dist/`. Linux cross builds use `dist/linux-<architecture>/` and a matching cross compiler. A macOS build for the other CPU uses `dist/macos-x64/` or `dist/macos-arm64/`. Omit `test` to build only.
- Keep the required password handshake, default file commands, native paths, the `os` command, host command execution, streamed output, concurrent sessions and `-f`/`-r` transfers covered by the smoke suites.

## Coding Guidelines for Agents

- Prefer clarity and portability over cleverness.
- Document any Windows-specific assumptions.
- Keep cryptographic code isolated, self-contained, and clearly marked as basic privacy for trusted networks, not full SSH security.
- When adding platform code, isolate it behind small functions.
- Do not introduce external dependencies unless absolutely necessary.
- Keep the `publish_windows_<target>.bat` scripts usable on a stock Win11 developer machine with MSVC installed.
- Leave extension points for future agent-specific protocol features.

---

*This file is the living brief for AI agents working on AgentSSH. Update it as the protocol and supported platforms evolve.*
