# Term Chat

A terminal chat program over TCP, written in C. It does one-to-one messaging and file transfers between a server and a client, with a full-screen terminal UI.

```
                         SERVER ACTIVE on port 5000
                           Connected to 192.168.1.20
192.168.1.20: hey, sending the build log
                  File received: downloads/build.log (48211 bytes)
You: got it, thanks
You: _
```

## Features

- Client-server chat over TCP, with `select()`-driven I/O (no busy-waiting, no threads needed)
- File transfer in both directions, up to 50 MB per file
- Raw-mode terminal UI: message history, scrollback, an editable input line, and redraw on window resize
- Hardened receive path: received files go into `./downloads/` only, names are sanitized, existing files are never overwritten, and symlinks are never followed
- Clean shutdown on `Ctrl+C`, with the terminal restored on every exit path

## Supported platforms

| Platform | Status |
|---|---|
| macOS (Apple Silicon and Intel) | Supported |
| Linux (Ubuntu, Debian, Fedora, Arch, ...) | Supported, tested with GCC and Clang |
| Windows | Supported through **WSL** (WSL 1 or WSL 2). Native Windows (MSVC, MinGW, MSYS) is not supported because the program needs `termios` and POSIX sockets. |

## Installing the build tools

You need a C11 compiler and `make`. `python3` is only needed for `make test`.

### macOS

```bash
xcode-select --install
```

This installs Apple's Command Line Tools, which provide `clang` (as `cc`), `make` and `python3`. Homebrew is not needed.

### Linux

| Distribution | Command |
|---|---|
| Ubuntu / Debian / Mint | `sudo apt update && sudo apt install build-essential python3` |
| Fedora / RHEL / Rocky | `sudo dnf install gcc make python3` |
| Arch / Manjaro | `sudo pacman -S --needed base-devel python` |
| openSUSE | `sudo zypper install gcc make python3` |

### Windows (WSL)

1. In an **administrator** PowerShell, run:
   ```powershell
   wsl --install
   ```
   This installs WSL 2 with Ubuntu. Reboot when it asks you to, then open **Ubuntu** from the Start menu and create your Linux user.
2. Inside Ubuntu, run:
   ```bash
   sudo apt update && sudo apt install build-essential python3 git
   ```
3. Clone the project into your **Linux home directory** (`~`), not under `/mnt/c/...`. The Windows drive mounts are much slower, and they ignore the `0600` permissions that received files get.

[Windows Terminal](https://aka.ms/terminal) is recommended. The old console host also works.

### Optional: Clang with sanitizers on Linux

`make DEBUG=1` uses AddressSanitizer and UBSan. With GCC this works out of the box. With Clang on Ubuntu or Debian, you also need the compiler runtime package that matches your Clang version:

```bash
sudo apt install clang libclang-rt-$(clang --version | grep -oP 'version \K[0-9]+')-dev
```

## Building

```bash
git clone https://github.com/0xzhrd/term_chat.git
cd term_chat
make
```

This produces `./chat` in the project root. Object files go in `build/`.

| Command | What it does |
|---|---|
| `make` | Optimized, hardened build (stack protector, `_FORTIFY_SOURCE`; RELRO and non-executable stack on Linux) |
| `make CC=clang` / `make CC=gcc` | Choose a compiler (the default is `cc`) |
| `make DEBUG=1` | `-O0 -g` build with AddressSanitizer and UBSan |
| `make test` | Builds, then runs the end-to-end test suite |
| `make clean` | Removes `build/` and `chat` |

The Makefile detects the OS with `uname -s` and applies the right flags. WSL reports `Linux`, so it is handled the same as Linux.

## Usage

Start the server, choosing a port between 1 and 65535 (ports above 1024 do not need root):

```bash
./chat server 5000
```

Connect from another terminal or machine. The host can be an IPv4 address, an IPv6 address, or a hostname:

```bash
./chat client 127.0.0.1 5000
./chat client my-macbook.local 5000
```

The server takes one client at a time. When the client leaves, the server waits for the next connection. Stop it with `Ctrl+C`.

### Commands

| Type this | Effect |
|---|---|
| any text + `Enter` | Send a message |
| `::send /path/to/file` | Send a file (`~/` is expanded) |
| `::quit` | Disconnect and exit |

### Keys

| Key | Action |
|---|---|
| `←` / `→` | Move the cursor in the input line |
| `Home` / `End` | Jump to the start or end of the input line |
| `Backspace` / `Delete` | Delete before or under the cursor |
| `↑` / `↓` | Scroll the history one line |
| `PgUp` / `PgDn` | Scroll the history one page |
| `Ctrl+C` | Exit immediately (the terminal is restored) |

Some terminals keep `PgUp`/`PgDn` for their own scrollback. In macOS Terminal.app, use `Shift+PgUp`/`Shift+PgDn` (`fn+Shift+↑/↓` on a laptop keyboard), or use the arrow keys. Windows Terminal and most Linux terminals pass `PgUp`/`PgDn` through.

The input line accepts printable ASCII only.

### Received files

Received files are saved in `downloads/`, under the directory you started `chat` from, with permissions `0600`.

- Names are reduced to letters, digits, `.`, `_` and `-`. Any directory part (`../`, `/etc/`, `C:\`) is removed, and a leading `.` becomes `_`, so a peer cannot drop hidden files such as `.bashrc`.
- If the name already exists, the file is saved as `name_1.ext`, `name_2.ext`, and so on. Nothing is overwritten.
- Files larger than 50 MB are refused.

## Connecting across machines

**Same machine:** use `127.0.0.1` or `localhost`.

**Same network (LAN):** run the client with the server machine's IP address. To find that address:

| OS | Command |
|---|---|
| macOS | `ipconfig getifaddr en0` (Wi-Fi) |
| Linux | `hostname -I` |
| Windows | `ipconfig` in PowerShell |

You may need to allow the port through the firewall:

- **macOS:** the first time the server runs, macOS may ask whether `chat` may accept incoming connections. Click **Allow**. If you missed the prompt, go to System Settings → Network → Firewall → Options.
- **Linux with ufw:** `sudo ufw allow 5000/tcp`
- **Linux with firewalld:** `sudo firewall-cmd --add-port=5000/tcp`

### WSL networking

Running the **client** inside WSL works with no extra setup, because outbound connections always work. Running the **server** inside WSL 2 depends on where the client is:

- **Client on the same Windows PC** (in WSL or a Windows app): use `localhost`. It works by default.
- **Client on another machine on the LAN:** WSL 2 uses NAT by default, so other machines cannot reach it. There are two fixes:

  **Option A: mirrored networking** (Windows 11 22H2 or later; recommended)

  Create or edit `%USERPROFILE%\.wslconfig` on Windows:
  ```ini
  [wsl2]
  networkingMode=mirrored
  ```
  Then run `wsl --shutdown` in PowerShell and reopen Ubuntu. WSL now shares the Windows IP address. Allow the port through the Hyper-V firewall (in an admin PowerShell):
  ```powershell
  New-NetFirewallHyperVRule -Name "term_chat" -DisplayName "term_chat" -Direction Inbound -VMCreatorId '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -Protocol TCP -LocalPorts 5000
  ```

  **Option B: port proxy** (Windows 10, or NAT mode)

  In an admin PowerShell:
  ```powershell
  $wslIp = (wsl hostname -I).Split(" ")[0]
  netsh interface portproxy add v4tov4 listenport=5000 listenaddress=0.0.0.0 connectport=5000 connectaddress=$wslIp
  New-NetFirewallRule -DisplayName "term_chat" -Direction Inbound -Protocol TCP -LocalPort 5000 -Action Allow
  ```
  The WSL IP address can change after a reboot. If it does, run the commands again.

  Clients then connect to the **Windows** machine's IP address.

WSL 1 shares the Windows network stack, so it only needs the Windows firewall rule.

## Testing

```bash
make test
```

The test suite (`tests/e2e_test.py`, Python standard library only) runs a real server and client, each on its own pseudo-terminal, and types into them. It checks:

- Messages in both directions
- Line editing
- File transfer in both directions, byte for byte
- Duplicate filenames
- Recovery from bad paths
- Window resize and escape-sequence handling
- `::quit`
- A malicious peer sending `../escaped.txt` and an oversized file announcement
- Clean shutdown on `SIGINT`

Run it under the sanitizers with `make clean && make DEBUG=1 && make test`.

## Project layout

```
term_chat/
├── Makefile             Portable build (macOS / Linux / WSL)
├── README.md
├── include/
│   ├── common.h         Limits, timeouts, shared globals
│   ├── net.h            Socket helpers + wire protocol constants
│   ├── session.h        run_server / run_client / chat_session
│   ├── transfer.h       File transfer API
│   └── ui.h             Terminal control, key codes, chat screen
├── src/
│   ├── main.c           Argument parsing, signal handling, dispatch
│   ├── server.c         Listen / accept loop
│   ├── client.c         Connect
│   ├── session.c        Chat loop shared by both sides (select on socket + keyboard)
│   ├── net.c            listen/connect (getaddrinfo), send_all, recv_all, timeouts
│   ├── transfer.c       File send/receive, filename sanitizing
│   ├── terminal.c       termios raw mode, key decoding
│   └── ui.c             Message history, rendering, input line
└── tests/
    └── e2e_test.py      End-to-end test suite
```

## Protocol

Chat messages are sent as raw text. A file transfer works like this:

```
sender                                  receiver
  "FILE_RECV"            ───────────▶
                         ◀───────────   "ACK"
  uint32 size (network byte order)
  uint8  name length
  name bytes
  file data (size bytes) ───────────▶   saved to downloads/
```

The sender checks the file (that it exists, is a regular file, and is within the size limit) **before** it sends the offer. The receiver always consumes exactly `size` bytes, even when it rejects or cannot save the file, so the connection stays in sync for the chat that follows.

## Limitations

- **No encryption or authentication.** Everything travels in plain text. Use it on networks you trust, or tunnel it (`ssh -L 5000:localhost:5000 user@host`, Tailscale, WireGuard).
- **One client at a time.** Extra clients queue until the current one leaves.
- **Server listens on IPv4 only.** Clients can resolve IPv6, but they fall back to the server's IPv4 address.
- **Messages are not length-prefixed.** If two messages arrive in the same TCP read, they appear as one line. This is rare with interactive typing. For the same reason, the exact text `FILE_RECV` is reserved and cannot be sent as a chat message.
