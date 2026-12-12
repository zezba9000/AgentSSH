# AGENTS.md — AgentSSH

## Project Overview

**AgentSSH** (`assh`) is an ultra-portable SSH subset designed for:

- Classic Mac / embedded systems with very old compilers that cannot run modern OpenSSH.
- Environments where a minimal, less-secure SSH-compatible protocol is acceptable (e.g., internal agent tooling, controlled networks, legacy hardware).
- AI agent use-cases that may later benefit from non-standard extensions (to be defined).

The initial focus is a clean, modern-C (≤ C11) implementation that builds with **MSVC**, **Clang**, and **GCC**. Windows (Win11) is the current primary platform; only the Windows-specific code needed for MSVC is required at this stage. Other compilers and platforms will be added later.

### Naming

- Client binary: `assh` (Unix) / `assh.exe` (Windows)
- Server binary: `asshd` / `asshd.exe` (to be introduced)

## Goals

1. **Portability first** — code must compile on old and new toolchains. Prefer C11 or earlier. Avoid VLA, complex designated initializers, and other features that break on older MSVC / GCC.
2. **Minimal protocol subset** — implement only what is required for basic interactive and command execution. Full RFC 4251–4254 compliance is *not* a goal.
3. **Platform-agnostic command interface** — the client can send high-level “commands” that the server interprets. These commands must work even on non-POSIX systems (Windows, classic Mac, etc.).
4. **Windows-first for now** — use Win32 APIs where needed. No POSIX shims required yet. MSVC is the primary Windows compiler; Clang/GCC on Windows can be supported later if easy.
5. **AI-agent friendly** — leave clear extension points for future non-standard agent-oriented commands. The client additionally exposes an HTTP REST JSON API so agents can drive it remotely (commands appear in the terminal as if typed by the user).

## Authentication

The server requires a single nonempty shared password. Both programs use `ASSH_PASSWORD` or prompt without echo on a console. Authenticate once per connection before accepting commands. There is no passwordless mode, user database, or public-key authentication.

After login, `ls`, `cd`, and `cat` work without special configuration. The server's working directory is `/` by default; `--root` optionally selects a different directory.

## Encryption

Encryption is optional and **not to be implemented yet**.

When added, encryption must be:
- Entirely self-contained (baked into the shipping C source — no external crypto libraries).
- Portable across the same old and new compilers the rest of the project targets.
- Basic / minimal (sufficient for casual privacy on trusted networks, not equivalent to modern OpenSSH).

Until then the protocol runs in the clear. Design the wire format so encryption can be added later as an optional layer without breaking the unencrypted path.

## HTTP REST API (Client-side)

The **client** (not the server) may expose an HTTP server that AI agents can use to send commands via a RESTful JSON API. The client does **not** have the same strict portability constraints as the server/protocol code.

When the client receives a command event over HTTP, it must log the command to the console/terminal output exactly as if the user had typed it interactively. This keeps the local user informed of agent-driven activity.

Details of the exact endpoints and JSON schema are TBD; the important requirements are:
- RESTful + JSON
- Commands arriving this way appear in the terminal log as user-typed input
- This feature lives only on the client side

## Non-Goals (for now)

- Full cryptographic security equivalent to modern OpenSSH.
- Public-key or multi-user authentication.
- Support for every SSH channel type or subsystem.
- POSIX emulation on Windows.
- Support for compilers older than those that can handle C11 (planned for later).
- Any encryption (deferred; must remain portable and self-contained when added).

## Architecture Notes

- `main.c` is the current entry point (blank). Split into client and server later.
- Protocol code should be separated from platform code (`win32_*.c` / `posix_*.c` style).
- Command execution should go through an abstract interface so the same high-level commands work on Windows and (future) non-POSIX targets.
- Prefer simple, explicit state machines over heavy frameworks.

### Suggested high-level command model (initial)

Client → Server examples (exact wire format TBD):

- `exec <command>` — run a command and stream output
- `shell` — interactive shell (if supported on platform)
- `status` — query agent/server capabilities
- Future: `upload`, `download`, `capability`, agent-specific verbs

The server must understand these even when the underlying OS is not POSIX.

## Build & Tooling

### Current targets

- MSVC (Windows, primary)
- Clang
- GCC

Language: C11 or earlier.

### publish.bat

A `publish.bat` should exist at the repo root that:

1. Configures / builds the client (`assh.exe`) for the current Windows environment using MSVC (or the available compiler).
2. Optionally produces a release package.
3. Is simple and self-contained so it can be run from a developer command prompt.

Example responsibilities for `publish.bat`:

- Set up the MSVC environment if needed (`vcvars64.bat` or equivalent).
- Compile `main.c` (and any other sources) into `assh.exe`.
- Copy the resulting binary to a `dist/` or `publish/` folder.
- Report success/failure clearly.

## Coding Guidelines for Agents

- Prefer clarity and portability over cleverness.
- Document any Windows-specific assumptions.
- Keep any future cryptographic code isolated, self-contained, and clearly marked as “basic / not full security”. Do not implement encryption yet.
- When adding platform code, isolate it behind small functions.
- Do not introduce external dependencies unless absolutely necessary.
- Write the `publish.bat` so it works on a stock Win11 developer machine with MSVC installed.
- Leave extension points for future agent-specific protocol features.

## Immediate Next Steps

1. Flesh out `main.c` into a minimal client skeleton that can be built to `assh.exe`.
2. Create `publish.bat`.
3. Define the initial platform-agnostic command protocol (even if only stubbed).
4. Keep the required password handshake and default file commands covered by the smoke tests.

---

*This file is the living brief for AI agents working on AgentSSH. Update it as the protocol and supported platforms evolve.*
