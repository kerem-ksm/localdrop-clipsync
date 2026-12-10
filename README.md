# LocalDrop & ClipSync

[![CI](https://github.com/kerem-ksm/localdrop-clipsync/actions/workflows/ci.yml/badge.svg)](https://github.com/kerem-ksm/localdrop-clipsync/actions/workflows/ci.yml)
[![C11](https://img.shields.io/badge/C-11-blue.svg)](https://en.wikipedia.org/wiki/C11_(C_standard_revision))
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey.svg)

**Peer-to-peer file transfer and clipboard sync for the local network — no
internet, no cloud, no accounts.** A dependency-free C11 application with its
own binary protocol, a portable platform layer (Winsock2 / BSD sockets, Win32 /
pthreads) and a test suite that runs under AddressSanitizer and UBSan in CI.

Real output from two instances syncing (the CLI speaks Turkish: *dinliyor* =
listening, *keşif* = discovery, *pano* = clipboard):

```text
$ localdrop sync-clip --name ClipA
LocalDrop dinliyor: "ClipA"  TCP 47861  →  ./received  (4 eşzamanlı aktarım)
ClipSync açık: win32 (metin, en çok 1 MiB)
[keşif] + katıldı: ClipB (192.168.1.115:47862)
[pano] → ClipB (43 B)
[pano] ← ClipB (7 B) panoya yazıldı
```

Source comments and the in-depth design notes in [`docs/`](docs) are written
in Turkish; this README is the English entry point.

---

## Overview & Problem Statement

Moving a file or a snippet of text between two machines on the same desk is
still oddly painful: cloud drives need accounts and an internet round-trip,
USB sticks need hands, and vendor tools only work inside one ecosystem.

LocalDrop solves this on the LAN itself:

- devices **find each other automatically** (UDP multicast, no IPs to type),
- files stream directly over TCP with **end-to-end SHA-256 verification**,
- copied text appears on the other machine's clipboard **without echo loops**,
- everything works the same on **Windows, Linux and macOS** from one codebase.

## Key Features

| Feature | How |
|---|---|
| **Fixed-memory streaming** | Files move in 64 KiB chunks. Each side holds one chunk buffer and one packet buffer, whatever the file size. Header, chunk prefix and payload go out in one scatter-gather `sendv`/`sendmsg` with no intermediate copy. SHA-256 is computed incrementally in a single pass. |
| **Multicast discovery** | `239.255.42.99:47800` (TTL 1). Peers send ANNOUNCE every 2 s, answer QUERY and send BYE on exit; a peer expires after 6 s of silence. `--iface <ip>` pins discovery and TCP to one adapter (for VPN or Hyper-V hosts). |
| **Concurrent worker pool** | An acceptor thread feeds a bounded MPMC queue that N workers drain (`--workers N`). A thread-safe **approval broker** shows prompts from concurrent transfers one at a time, in FIFO order. |
| **Loop-free ClipSync** | Remembers the SHA-256 and timestamp of the last synced content plus a ring of recent `(origin_id, clip_id)`. Skips empty, unchanged and >1 MiB content, and drops own, duplicate and bad-hash packets. Read and write of the clipboard share one lock with the dedup decision, so stale content can never be echoed back. |
| **Crash-safe receive** | Data is written to `*.ldpart`, `fsync`ed, then renamed without overwriting (`name (1).ext` on collision). Hash mismatch, cancel or error removes the partial file. |
| **Graceful shutdown** | Real Ctrl+C handling (`SetConsoleCtrlHandler` / `sigaction`). In-flight transfers get `ERROR CANCELLED`, partial files are deleted and peers receive BYE. |

## Architecture & Protocol Flow

```text
src/
├── core/       byte order, CRC-32, SHA-256, LDCS packet codec      (pure C11)
├── util/       bounded MPMC queue, approval broker
├── net/        framing (conn), discovery, transfer, worker-pool server
├── clipboard/  dedup state machine (pure), ClipSync engine
├── platform/   PAL: win32/ (Winsock2, Win32 threads, CF_UNICODETEXT)
│               posix/ (BSD sockets, pthreads, pbcopy/wl-copy/xclip)
└── app/        CLI: listen · sync-clip · send · peers · ifaces
```

Application code never includes an OS header. Each platform's sources are
picked **per file** by CMake instead of through `#ifdef` towers
([ARCHITECTURE.md](docs/ARCHITECTURE.md)).

Every packet carries a 24-byte big-endian header: magic `LDCS`, version,
type, flags, seq, payload length, payload CRC-32 and header CRC-32
([PROTOCOL.md](docs/PROTOCOL.md)).

### File transfer

```mermaid
sequenceDiagram
    autonumber
    participant S as Sender
    participant R as Receiver (worker thread)
    participant U as User (approval broker)
    S->>R: TCP connect + DISCOVERY(ANNOUNCE)
    R-->>S: DISCOVERY(ANNOUNCE)
    S->>R: FILE_META (name, size, chunk size)
    R->>U: approval request (queued, FIFO)
    U-->>R: accept / reject (≤110 s)
    alt rejected / bad name / no space
        R-->>S: ERROR (REJECTED | BAD_NAME | NO_SPACE)
    else accepted
        R-->>S: ACK(FILE_META) and open name.ldpart
        loop each 64 KiB chunk (streamed, no per-chunk ACK)
            S->>R: FILE_CHUNK (index, data), both sides update SHA-256
        end
        S->>R: FILE_END (total bytes, SHA-256)
        alt hashes match
            R-->>S: ACK(FILE_END) after fsync and no-replace rename
        else mismatch
            R-->>S: ERROR(HASH_MISMATCH) and delete .ldpart
        end
    end
    Note over S,R: The receiver may send ERROR at any time (disk full,<br/>Ctrl+C → CANCELLED). The sender polls between chunks.
```

### Discovery and ClipSync

```mermaid
sequenceDiagram
    participant A as Device A
    participant G as Multicast 239.255.42.99:47800
    participant B as Device B
    A->>G: QUERY (on start)
    B->>G: ANNOUNCE (name, TCP port, caps = FILE | CLIP_TEXT)
    G-->>A: B joined
    loop every 2 s
        A->>G: ANNOUNCE
        B->>G: ANNOUNCE
    end
    Note over A: user copies text, dedup → SEND
    A->>B: TCP · CLIPBOARD(clip_id, origin=A, SHA-256, text)
    Note over B: dedup → APPLY, last_hash := h, write clipboard
    B-->>A: ACK(CLIPBOARD)
    Note over B: watcher sees change, but hash == last_hash → no echo
    B->>G: BYE (Ctrl+C)
    G-->>A: B left (immediately, not after the 6 s timeout)
```

## Build & Usage

Requirements: CMake ≥ 3.16 and a C11 compiler. No third-party libraries.

**Windows (MSYS2 UCRT64 or WinLibs MinGW-w64)**
```powershell
cmake -S . -B build -G "MinGW Makefiles" -DLD_WARNINGS_AS_ERRORS=ON
cmake --build build -j 8
ctest --test-dir build --output-on-failure
```

**Linux** (clipboard sync needs `wl-clipboard`, `xclip` or `xsel`)
```sh
cmake -S . -B build -DLD_WARNINGS_AS_ERRORS=ON -DLD_ENABLE_SANITIZERS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

**macOS**
```sh
cmake -S . -B build -DLD_WARNINGS_AS_ERRORS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

**CLI**
```sh
localdrop listen --name desktop --dir ./received   # receive (asks per file)
localdrop listen --yes --workers 8                 # auto-accept, 8 concurrent transfers
localdrop sync-clip --name laptop                  # receive files + sync clipboard text
localdrop peers --wait 3                           # list devices on the LAN
localdrop send report.pdf --to desktop             # send by name (or --to 192.168.1.20[:port])
localdrop ifaces                                   # list IPv4 adapters
localdrop listen --iface 192.168.1.115             # pin discovery + TCP to one adapter
```

You can try everything on one machine (two receivers on different ports,
ClipSync between the real clipboard and a text file via `--clip-file`). See
[docs/TESTING.md](docs/TESTING.md).

## Engineering Highlights & Benchmarks

Measured on a Windows 10 laptop (MinGW-w64 GCC, loopback):

| Metric | Result |
|---|---|
| Single 100 MiB transfer, end-to-end verified | **≈ 59 MiB/s**, SHA-256 checked independently with `sha256sum` |
| 3 concurrent transfers (57 MiB + 38 MiB + 1 KB) | all finished in ≈ 1.0 s, hashes match the source files |
| Stop server mid-transfer (30 s idle timeout configured) | **≈ 190 ms** (30 016 ms before the fix below) |
| Real console Ctrl+C on a listener mid-transfer | exits with code 0 in **≈ 235 ms**. The sender gets `CANCELLED`, the `.ldpart` is removed and BYE is observed. |

**The Windows `select()` / `shutdown()` trap.** On POSIX, calling `shutdown()`
on a socket from another thread wakes a thread blocked in `poll()`. On
Windows it does **not** wake a thread blocked in `select()`: the first
implementation of server stop waited the full 30 s idle timeout, which a
test caught. The fix makes cancellation explicit. Every connection carries
a cancel hook, and socket waits are sliced into 200 ms polls that check it.
This gives deterministic, platform-independent cancellation with no
self-pipe tricks.

**Path-traversal and hostile-input hardening.** Incoming file names must be
a single safe component. The receiver rejects:
- `/`, `\` and `<>:"|?*`, control characters, `.` and `..`,
- names with a trailing dot or space,
- Windows reserved names (`CON`, `NUL`, `COM1`, …),
- invalid or overlong UTF-8.

Tests feed `../`-style names, out-of-order chunks, wrong hashes,
bit-flipped headers and truncated payloads as raw packets.

**Concurrency without races.**
- **Worker pool:** the "is stopping?" check and active-socket registration
  share one lock, so `stop()` either sees a connection or the worker never
  serves it. A worker leaves the registry *before* closing its socket, so a
  reused handle is never shut down by mistake.
- **Approval broker:** request records live on the requesting thread's
  stack, so the broker allocates nothing.
- **Shared protocol state:** CRC tables are compile-time constants, so no
  shared state is initialized lazily.

**Tests that prove behaviour, not just call functions** (11 CTest suites):
- a barrier-based test that fails unless N transfers are inside the
  receiver *at the same time*,
- a two-node simulation proving one copy produces exactly one message,
  including simultaneous copies on both nodes,
- a process-level test that delivers a real console Ctrl+C (Windows) or
  SIGINT (POSIX) and asserts exit code, `CANCELLED`, cleanup and BYE,
- NIST SHA-256 vectors and a protocol test vector.

CI builds with `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
-Werror` on GCC, Clang and MinGW. On Linux it also runs the whole suite
under **AddressSanitizer + LeakSanitizer + UBSan** with fatal reporting.

## Security Considerations & Limitations

**Threat model (v1): a trusted home or office LAN.** LocalDrop v1 has **no
authentication and no encryption**:
- any device on the same broadcast domain can see announcements,
- it can offer files (each one still needs explicit approval unless `--yes`),
- with `sync-clip` running, it can write text to your clipboard,
- traffic can be read by anyone able to sniff the LAN.

Do not run `--yes` or `sync-clip` on untrusted networks.

What *is* defended:
- strict size limits on every field (8 MiB per packet, 1 MiB per clipboard
  item, 1024-byte names),
- CRC-32 on header and payload, SHA-256 on content,
- path-traversal and reserved-name rejection,
- no overwrite of existing files, and removal of partial files on any
  failure,
- multicast TTL 1, so discovery never leaves the subnet.

Current limitations:
- plain-text clipboard only (PNG/HTML formats are reserved in the protocol),
- IPv4 only,
- concurrent copies on two devices resolve as last-writer-wins,
- clipboard polling on Linux/macOS uses external tools.

**Roadmap (v2)**
- **Pairing and encryption:** PSK or short-code pairing (SPAKE2-style) and
  TLS 1.3 / Noise-protected channels, plus an allow-list of paired
  `device_id`s for clipboard writes.
- **IPv6** discovery (`ff02::` link-local multicast) and dual-stack TCP.
- Native, event-driven clipboard watchers (`AddClipboardFormatListener`,
  XFixes / `wlr-data-control`, `NSPasteboard`). Image clipboard support.
- Resumable transfers, parallel streams for 10 GbE, persistent device
  identity.

## Documentation

- [docs/PROTOCOL.md](docs/PROTOCOL.md): LDCS v1 wire format, packet types,
  flows and error codes
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): platform abstraction,
  threading and shutdown design
- [docs/TESTING.md](docs/TESTING.md): test suites and single-machine
  walkthroughs

## License

[MIT](LICENSE)
