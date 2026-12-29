# Term Chat

An encrypted terminal chat program over TCP, written in C. Two people who share a passphrase can exchange messages and files, with a full-screen terminal UI.

```
                         SERVER ACTIVE on port 5000
        Connected to 192.168.1.20. Encrypted, and it knows the passphrase.
192.168.1.20: hey, sending the build log
                          File offer: build.log
       48211 bytes. Type ::accept to save it in downloads/, or ::reject.
You: ::accept
                  File received: downloads/build.log (48211 bytes)
You: got it, thanks
You: _
```

## Features

- Client-server chat over TCP, with `select()`-driven I/O (no busy-waiting, no threads needed)
- End-to-end encryption, unlocked by a [shared passphrase](#the-passphrase). Nobody without it can join, read or alter a chat
- File transfer in both directions, up to 50 MB per file. You approve each file, and you can keep chatting while it moves
- Full-screen terminal UI: 1,000 lines of scrollback that wrap to the window width, an editable input line, and redraw on window resize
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

This produces `./chat` in the project root. Object files go in `build/release/` (or `build/debug/` for `DEBUG=1`), so switching between the two never mixes objects.

| Command | What it does |
|---|---|
| `make` | Optimized, hardened build (stack protector, `_FORTIFY_SOURCE`; RELRO and non-executable stack on Linux) |
| `make CC=clang` / `make CC=gcc` | Choose a compiler (the default is `cc`) |
| `make DEBUG=1` | `-O0 -g` build with AddressSanitizer and UBSan |
| `make test` | Builds, then runs the crypto test vectors and the end-to-end test suite |
| `make clean` | Removes `build/` and `chat` |

The Makefile detects the OS with `uname -s` and applies the right flags. WSL reports `Linux`, so it is handled the same as Linux.

## Usage

One person runs the server, the other connects to it. Both type the same passphrase.

Start the server, choosing a port between 1 and 65535 (ports above 1024 do not need root):

```bash
./chat server 5000
```

Connect from another terminal or machine. The host can be an IPv4 address, an IPv6 address, or a hostname:

```bash
./chat client 127.0.0.1 5000
./chat client my-macbook.local 5000
```

### The passphrase

The passphrase does two jobs: it decides who may join, and it protects everything you send. There are no accounts and no key files. If both of you type the same passphrase, you are connected and encrypted.

**1. Agree on a passphrase.** Let the program make a strong one:

```console
$ ./chat passphrase
z21js-4wr46-z5vbq-dbjpa
```

Or choose your own, for example five or six random words. It must be 12 to 127 characters: letters, digits, spaces and symbols from a US keyboard. Accented letters and emoji are refused, because different systems encode them differently. Capitals, spaces and dashes all count.

**2. Tell the other person privately.** Say it in person or on a phone call, or use a messenger you already trust. Anyone who learns the passphrase can pose as either of you, so don't put it in a public channel, a ticket or a Git repository.

**3. Start the server.** It asks twice, to catch typing mistakes. Nothing appears while you type; that is normal.

```console
$ ./chat server 5000
Choose a passphrase:
Repeat it:
```

**4. Connect.** The client asks once:

```console
$ ./chat client 192.168.1.10 5000
Passphrase:
Connecting to 192.168.1.10:5000...
```

When the chat screen opens, each program has proved to the other that it knows the passphrase. There is nothing else to check.

**If it doesn't work:**

| Message | Meaning |
|---|---|
| `Wrong passphrase: it does not match the server's.` | The two passphrases differ. Check capitals, spaces and dashes. If you are sure yours is right, something other than your friend's server may be answering. |
| `Refused 192.168.1.20: wrong passphrase (3 in a row)` (server) | Someone connected with a different passphrase. One is probably a typo. Many in a row is somebody guessing. |
| `No answer. The server may be busy with someone else, or be an older version.` | The server is already in a chat, is making you wait after wrong attempts, or predates encryption. |
| `The other side is not a compatible term_chat server.` | Another program is using that port, or the versions differ. |

**Good to know:**

- The passphrase is never sent, not even in encrypted form, and never written to disk. You type it each time you start the program. The server keeps it in memory until it stops.
- To change it, restart the server with a new one.
- After a wrong passphrase the server waits before it takes the next connection: 1 second, then 2, 4 and at most 8. That limits guessing to about 10,000 tries a day, far too few to find a random passphrase, but enough to find `password1234`.
- Someone who records your chats and learns the passphrase *later* still cannot decrypt the recordings. Every session uses new keys.
- Use a different passphrase for each person you talk to. The program checks "knows the passphrase", not "is Alice".

### One chat at a time

The server takes **one client at a time**. When the client leaves, the server waits for the next connection. Stop it with `Ctrl+C`.

A second client that connects meanwhile waits up to 15 seconds for its turn, then gives up with "No answer".

### Commands

| Type this | Effect |
|---|---|
| any text + `Enter` | Send a message |
| `::send /path/to/file` | Offer a file. `~/` is expanded, and you can drag a file into the terminal instead of typing its path |
| `::accept` | Accept the file you were offered |
| `::reject` | Decline it |
| `::cancel` | Stop a transfer in progress, in either direction |
| `::quit` | Disconnect and exit |

### Keys

| Key | Action |
|---|---|
| `←` / `→` | Move the cursor in the input line |
| `Home` / `End` | Jump to the start or end of the input line |
| `Backspace` / `Delete` | Delete before or under the cursor |
| `↑` / `↓` | Scroll the history one line |
| `PgUp` / `PgDn` | Scroll the history one page |
| Mouse wheel | Scroll the history (on terminals that support it; see below) |
| `Esc` | Jump back to the latest message |
| `Ctrl+L` | Redraw the screen |
| `Ctrl+C` | Exit immediately (the terminal is restored) |

Some terminals keep `PgUp`/`PgDn` for their own scrollback. In macOS Terminal.app, use `Shift+PgUp`/`Shift+PgDn` (`fn+Shift+↑/↓` on a laptop keyboard), or use the arrow keys. Windows Terminal and most Linux terminals pass `PgUp`/`PgDn` through.

The input line accepts printable ASCII only.

### Message history

The last 1,000 lines (messages and system notices) are kept in memory. Scrolling moves through screen rows, so long wrapped messages scroll smoothly, and the whole history can be reached whatever the window height.

When you scroll up, the second-to-last row shows how far up you are. Messages that arrive while you're reading history don't move the view. Instead, the status line counts them ("2 new below"), and `Esc` jumps back to the latest message.

The chat runs on the terminal's alternate screen, the same way `vim` and `less` do. It doesn't fill your terminal's own scrollback, and your shell is back as it was when you exit. That also means the terminal's own scrollbar won't show chat history; use the keys above. Several terminals (macOS Terminal.app, GNOME Terminal and xterm, for example) turn mouse-wheel movement into `↑`/`↓` on the alternate screen, so the wheel scrolls the chat. If yours doesn't, the keys always work. In iTerm2 this is a setting: Settings → Advanced → "Scroll wheel sends arrow keys when in alternate screen mode".

History is not saved to disk. It is gone when the program exits.

### Received files

When the other side offers a file you see its name and size. Nothing is written to your disk until you type `::accept`. The file is then saved in `downloads/`, under the directory you started `chat` from, with permissions `0600`.

- Names are reduced to letters, digits, `.`, `_` and `-`. Any directory part (`../`, `/etc/`, `C:\`) is removed, and a leading `.` becomes `_`, so a peer cannot drop hidden files such as `.bashrc`.
- If the name already exists, the file is saved as `name_1.ext`, `name_2.ext`, and so on. Nothing is overwritten.
- Files larger than 50 MB are refused.
- If a transfer is cancelled or the connection drops, the incomplete file is deleted.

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

`tests/crypto_test.c` checks the key exchange against the official CPace test vectors. `tests/e2e_test.py` (Python standard library only) then runs a real server and client, each on its own pseudo-terminal, and types into them. It checks:

- **Normal use:** messages, line editing, scrollback, resizing, file transfer in both directions byte for byte, accept / reject / cancel, chatting during a transfer, clean exit
- **Bad timing:** messages that cross a file offer, both sides sending at once, a client that had to queue, all with added network latency
- **Someone without the passphrase:** wrong guesses and the growing delay, garbage, degenerate keys, reflected messages, silent connections, a fake server
- **Someone who controls the network:** reading, altering, replaying and cutting the connection
- **A malicious peer who knows the passphrase:** path traversal, hidden files, symlinks, oversized files, sending without consent, terminal escape sequences, forged-looking lines, floods, and a list of protocol violations

The attacks come from `tests/peer.py`, a second implementation of the protocol in pure Python that shares no code with the C program. The suite takes about a minute, most of it waiting out the delays it tests.

Run it under the sanitizers with `make DEBUG=1 test`.

## Project layout

```
term_chat/
├── Makefile             Portable build (macOS / Linux / WSL)
├── README.md
├── include/             Headers; common.h holds the limits and timeouts
├── src/
│   ├── main.c           Argument parsing, signal handling, dispatch
│   ├── server.c         Listen, log in one client at a time, slow down guessing
│   ├── client.c         Connect and log in
│   ├── secure.c         Passphrase prompt and rules, login handshake, session keys
│   ├── cpace.c          CPace password-authenticated key exchange
│   ├── conn.c           Encrypted, framed, non-blocking connection
│   ├── session.c        Chat loop shared by both sides (select on socket + keyboard)
│   ├── transfer.c       File transfer state machines, filename sanitizing
│   ├── net.c            Sockets, I/O with deadlines
│   ├── terminal.c       termios raw mode, key decoding, hidden input
│   └── ui.c             Scrollback ring buffer, word-wrapped rendering, input line
├── tests/
│   ├── crypto_test.c    Official CPace test vectors
│   ├── e2e_test.py      End-to-end and attack tests
│   └── peer.py          Independent Python implementation of the protocol
└── third_party/
    └── monocypher/      Monocypher 4.0.3, unmodified (BSD-2-Clause or CC0)
```

## Protocol

Version 2. It is not compatible with versions of term_chat from before encryption.

### Login

```
server                                              client
  "TRMCHAT" 0x02 | random_s (16)     ───────────▶
                                     ◀───────────   "TRMCHAT" 0x02 | random_c (16) | Ya (32)
  Yb (32) | Tb (64)                  ───────────▶   checks Tb
  checks Ta                          ◀───────────   Ta (64)
```

This is [CPace](https://datatracker.ietf.org/doc/draft-irtf-cfrg-cpace/), suite CPACE-X25519-SHA512, with explicit key confirmation:

- `sid` = `random_s | random_c`, `PRS` = the passphrase, `CI` = `"term_chat/2"`, `ADa` = `"client"`, `ADb` = `"server"`
- `Ya`, `Yb` are the public shares; `Ta`, `Tb` are HMAC-SHA512 confirmation tags. The client checks `Tb` before it sends `Ta`
- The two record keys are the first and second 32 bytes of HKDF-SHA512(key = the CPace session key, salt = `sid`, info = `"term_chat/2 record keys"`): client to server, then server to client

CPace is a password-authenticated key exchange. Unlike "hash the passphrase and use it as a key", it leaves nothing on the wire that can be tested against a list of guesses, so an attacker gets one guess per connection to a live server.

### Records

After the login everything is sent in records:

```
uint32 length | 16-byte tag | encrypted( uint8 type | payload )
```

Integers are big-endian. `length` counts the encrypted part (1 to 16,389 bytes) and is authenticated along with it. The cipher is XChaCha20-Poly1305 as in Monocypher's `crypto_aead_write()`: the key is replaced after every record, so a record that is altered, replayed, reordered or left out ends the session.

| Type | Name | Payload | Direction |
|---|---|---|---|
| 1 | TEXT | 1 to 249 bytes | both |
| 2 | PING | none; sent after 15 s of silence | both |
| 3 | BYE | none | both |
| 10 | FILE_OFFER | uint32 id, uint32 size, name (1 to 255 bytes) | file sender |
| 11 | FILE_DATA | uint32 id, 1 to 16,384 bytes | file sender |
| 12 | FILE_CANCEL | uint32 id | file sender |
| 20 | FILE_ACCEPT | uint32 id | file receiver |
| 21 | FILE_REJECT | uint32 id; declines an offer or stops a transfer | file receiver |
| 22 | FILE_DONE | uint32 id; everything is on disk | file receiver |

Each side can have one outgoing file at a time, with increasing ids. A peer that breaks these rules is disconnected. A peer that sends nothing for 45 seconds is considered gone.

## Security

**Protected against** someone who can watch, change, record or replay your network traffic, and against strangers who can reach the port. They cannot read or alter messages and files, join a chat, or pose as either side, unless they know or guess the passphrase.

**A peer who knows the passphrase** can send you messages and offer files, but cannot write to your disk without your `::accept`, choose where a file goes, overwrite anything, control your terminal, or make a message look like it came from you.

**Not protected:**

- **Availability.** Anyone who can reach the port can keep the server busy with connections that never log in, and so keep your friend out. They learn nothing by it.
- **Traffic patterns.** An observer sees who talks to whom, when, and the size of each message and file.
- **Your computer.** Someone who controls your machine or your terminal sees what you see.
- **File contents.** Received files are not scanned. Be as careful with them as with an email attachment.

The cryptography comes from [Monocypher](https://monocypher.org), and the login follows a published specification (an IRTF draft on its way to becoming an RFC) and passes its test vectors. This program as a whole has not been audited by independent experts. Don't stake anyone's safety on it.

## Limitations

- **Two people per conversation.** It's 1:1 chat between the server and one client.
- **Server listens on IPv4 only.** Clients can resolve IPv6, but they fall back to the server's IPv4 address.
- **ASCII only.** Accented letters and emoji cannot be typed, so files with such names cannot be sent.
