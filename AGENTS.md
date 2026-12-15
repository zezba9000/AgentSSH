# AGENTS.md — AgentSSH

## Project Overview

**AgentSSH** (`assh`) is an ultra-portable SSH subset designed for:

- Classic Mac / embedded systems with very old compilers that cannot run modern OpenSSH.
- Environments where a minimal, less-secure SSH-compatible protocol is acceptable (e.g., internal agent tooling, controlled networks, legacy hardware).
- AI agent use-cases that may later benefit from non-standard extensions (to be defined).

The shared C code targets C11 or earlier. Supported builds are Windows 11 x64 with **MSVC** and Linux x64, ARM, ARM64 and RISC-V 64 with **Clang** or **GCC**.

### Naming

- Client binary: `assh` (Unix) / `assh.exe` (Windows)
- Server binary: `asshd` / `asshd.exe`

## Goals

1. **Portability first** — code must compile on old and new toolchains. Prefer C11 or earlier. Avoid VLA, complex designated initializers, and other features that break on older MSVC / GCC.
2. **Minimal protocol subset** — implement only what is required for basic interactive and command execution. Full RFC 4251–4254 compliance is *not* a goal.
3. **Platform-agnostic command interface** — the client can send high-level “commands” that the server interprets. These commands must work even on non-POSIX systems (Windows, classic Mac, etc.).
4. **Native adapters** — keep Win32 and Linux APIs behind the platform interfaces in `assh.h`.
5. **AI-agent friendly** — leave clear extension points for future non-standard agent-oriented commands. The client additionally exposes an HTTP REST JSON API so agents can drive it remotely (commands appear in the terminal as if typed by the user).

## Authentication

The server requires a single nonempty shared password. Both programs use `ASSH_PASSWORD` or prompt without echo on a console. Authenticate once per connection before accepting commands. There is no passwordless mode, user database, or public-key authentication.

After login, `ls`, `cd`, and `cat` work without special configuration. Sessions start in the server's working directory and can navigate local drives by default. Windows accepts both slash styles and returns canonical paths such as `C:/Users`. Only an explicit `--root` limits navigation to one tree with a virtual `/`.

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

`GET /status` and `POST /command` share the authenticated session. For
`pull` and `push`, HTTP carries only the command and the final status, never
the file. The client handles its own local file and streams bytes over the
AgentSSH connection. Keep these requirements:
- RESTful + JSON
- Commands arriving this way appear in the terminal log as user-typed input
- This feature lives only on the client side

## Non-Goals (for now)

- Full cryptographic security equivalent to modern OpenSSH.
- Public-key or multi-user authentication.
- Support for every SSH channel type or subsystem.
- POSIX emulation on Windows.
- Support for compilers older than those that can handle C11 (planned for later).
- External crypto libraries or a full SSH/TLS implementation.

## Architecture Notes

- Entry points are `main_client.c` and `main_server.c`.
- Keep protocol code separate from platform code (`win32_*.c` / `linux_*.c`).
- Command execution should go through an abstract interface so the same high-level commands work on Windows and (future) non-POSIX targets.
- `dotnet --info` and `gcc --version` are fixed server diagnostics. Resolve tools from trusted absolute `PATH` entries at startup. Never pass client input to an OS shell or the shared password to a child.
- `asshd` logs authenticated commands and errors, not handshake input, successful replies or file contents.
- Prefer simple, explicit state machines over heavy frameworks.

### Suggested high-level command model (initial)

Client → Server examples (exact wire format TBD):

- `exec <command>` — run a command and stream output
- `shell` — interactive shell (if supported on platform)
- `status` — query agent/server capabilities
- `pull REMOTE [LOCAL]` and `push LOCAL [REMOTE]` — binary file transfers to new files, respecting the server's `--root`
- Future: `capability`, agent-specific verbs

The server must understand these even when the underlying OS is not POSIX.

## Build & Tooling

- Windows x64: `publish_windows_x64.bat test` (MSVC and Windows SDK, PowerShell smoke tests).
- Linux: `./publish_linux_<target>.sh test` for `x64`, `arm`, `arm64` or `riscv` (RV64). Keep the shared build in `scripts/publish_linux.sh`. Tests require Python 3 and a host able to run the target binaries.
- Native builds publish the client and server in `dist/`. Linux cross builds use `dist/linux-<architecture>/` and a matching cross compiler. Omit `test` to build only.
- Keep the required password handshake and default file commands covered by both smoke suites.

## Coding Guidelines for Agents

- Prefer clarity and portability over cleverness.
- Document any Windows-specific assumptions.
- Keep cryptographic code isolated, self-contained, and clearly marked as basic privacy for trusted networks, not full SSH security.
- When adding platform code, isolate it behind small functions.
- Do not introduce external dependencies unless absolutely necessary.
- Keep `publish_windows_x64.bat` usable on a stock Win11 developer machine with MSVC installed.
- Leave extension points for future agent-specific protocol features.

---

*This file is the living brief for AI agents working on AgentSSH. Update it as the protocol and supported platforms evolve.*
