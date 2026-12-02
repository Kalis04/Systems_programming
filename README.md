# Peer-to-peer chat in C on Linux

A chat program in C. Copies of the program find each other on the local
network by UDP broadcast and then talk **directly** over TCP. No server is
involved: neither for discovery nor for messages.

Features:

| Feature | How |
|---|---|
| Minimum task: discovery + text chat | UDP broadcast beacon every 2 s, direct TCP connection, framed messages |
| Group chat (3+ users, each with each) | Full mesh: every program holds one TCP connection to every other program |
| Not only text | `/send PATH` sends any file or image; it arrives byte-identical (size + checksum verified) |
| Graphical user interface | `./chat-gui`, a GTK 3 window running the same chat core |
| Two virtual machines | Works across two VMs on one computer when both are on the same virtual network (Bridged or Host-only) |

## Build and run

```sh
git clone https://github.com/Kalis04/Systems_programming.git
cd Systems_programming
make
```

`make` always builds `./chat` (terminal). If GTK 3 is installed it also
builds `./chat-gui`. To get GTK on Ubuntu/Debian:

```sh
sudo apt install build-essential libgtk-3-dev
make
```

Start several copies, each in its own terminal:

```sh
./chat --nick alice        # terminal 1
./chat --nick bob          # terminal 2
./chat-gui --nick carol    # a window
```

Within about 2 seconds they find each other and print `*** bob joined ...`.
Then type a line and press Enter; everybody else sees it.

Options: `--nick NAME` (default `$USER`), `--port PORT` (TCP port, default
47475; without this option the next free port is taken, so several copies run
on one machine without typing anything), `--dir DIR` (where received files
go, default `received/`).

Commands inside the chat:

| Command | Meaning |
|---|---|
| any text | sent to everybody |
| `/send PATH` | send a file or image to everybody |
| `/who` | list my id and port and every connected peer |
| `/connect IP [PORT]` | connect by hand (only needed if broadcast is blocked) |
| `/quit` or Ctrl+C | say BYE to everybody and exit |

## Architecture

```
src/
  frame.h/.c      the message frame: encode/decode, read_all/write_all
  discovery.h/.c  the 80-byte UDP beacon and the broadcast socket
  peers.h/.c      the table of connected peers (one TCP socket each)
  filexfer.h/.c   sending/receiving files in chunks
  chat.h/.c       the chat core: one poll() loop that ties everything together
  ui.h            two functions the core calls to show output
  main_tui.c      terminal front end  -> ./chat
  main_gui.c      GTK front end       -> ./chat-gui
```

The core (`chat.c`) does not know whether it runs in a terminal or in a
window. It reads user lines from one file descriptor and shows output only
through `ui_line()` / `ui_peers()`:

```
            ./chat                                  ./chat-gui
   stdin --------> chat_run()             GTK thread          chat thread
   stdout <------- ui_line()=printf    [Send] -> write(pipe) -> chat_run() reads pipe
                                       window <- g_idle_add <- ui_line()
```

### One thread, one poll loop

`chat_run()` is a single-threaded event loop. Each turn it builds this array
and calls `poll()`:

| slot | descriptor | when readable |
|---|---|---|
| `pfd[0]` | TCP listening socket | `accept()` a new peer, send it HELLO |
| `pfd[1]` | UDP socket on port 47474 | a beacon arrived, maybe connect |
| `pfd[2]` | user input (stdin or GUI pipe) | a typed line or command |
| `pfd[3+i]` | TCP socket of peer *i* | a frame arrived (or `POLLOUT`: room for the next file chunk) |

The poll timeout is the time left until the next beacon is due, so the beacon
goes out every 2 s even while people are typing.

Peers are processed **downward** (`i = count-1 .. 0`) because removing peer
*i* moves the last peer into slot *i*.

### Discovery (no server)

Every program draws a random 32-bit `instance_id` at start-up and broadcasts
this 80-byte beacon to UDP port 47474 every 2 s, to `255.255.255.255`,
`127.255.255.255` and the broadcast address of every network interface:

| offset | size | field |
|---|---|---|
| 0 | 4 | magic `RBSC` |
| 4 | 1 | version 1 |
| 5 | 1 | type 0x01 (beacon) |
| 6 | 2 | tcp_port (big endian) |
| 8 | 4 | instance_id |
| 12 | 32 | public key (zero, unused) |
| 44 | 4 | nick_len (1..31) |
| 48 | 32 | nick, zero padded |

All copies on one machine bind the same UDP port with `SO_REUSEADDR`, so each
of them receives every beacon. A beacon with my own id is ignored.

**Connect rule:** when a beacon arrives from a program I am not connected to,
I connect only if **my id is lower**. The other side just accepts. So every
pair gets exactly one TCP connection, never two.

### Group chat = full mesh

With N programs, each holds N−1 TCP connections, N·(N−1)/2 in total (3 users →
3 connections, 4 users → 6). A typed line is written as one MESSAGE frame on
**every** connection. A new program joins automatically: its beacon makes it
connect to (or be connected by) every program already running.

### The message frame

Every TCP message is one frame. All multi-byte numbers are big endian and are
written byte by byte with shifts (`put_u32`/`get_u32`); no C struct is ever
written to the socket.

| offset | size | field |
|---|---|---|
| 0 | 4 | magic `RBSC` |
| 4 | 1 | version 1 |
| 5 | 1 | type |
| 6 | 2 | reserved, 0 |
| 8 | 4 | payload_len (0..65536) |
| 12 | n | payload |

| type | name | payload |
|---|---|---|
| 0x10 | HELLO | id(4) tcp_port(2) nick_len(4) nick |
| 0x11 | MESSAGE | timestamp(8) text_len(4) text (no trailing zero) |
| 0x12 | BYE | – |
| 0x40 | FILE_START | file_id(4) size(8) name_len(4) name |
| 0x41 | FILE_CHUNK | file_id(4) offset(8) data (≤16 KiB) |
| 0x42 | FILE_END | file_id(4) size(8) checksum(8) |

TCP is a byte stream without message boundaries, so `frame_read()` always
reads exactly 12 header bytes, checks magic and version, checks `payload_len`
against the 65536 maximum **before** reading anything else, and then reads
exactly `payload_len` bytes. A bad frame closes that connection (after a bad
header nobody knows where the next frame starts). Unknown types are ignored.

### How one message travels

1. Alice types `hi` + Enter. `poll()` reports `pfd[2]` readable.
2. `on_input()` reads the bytes, cuts them at `\n`, calls `handle_line("hi")`.
3. `send_message()` builds the payload: timestamp, text_len=2, `hi`.
4. For every peer, `frame_write()` sends the 12-byte header + payload on that
   peer's TCP socket.
5. In Bob's program `poll()` reports that socket readable.
6. `frame_read()` reads the header, validates it, reads the 14-byte payload.
7. `handle_frame()` checks `text_len == payload_len − 12` and prints
   `[12:00:01] alice: hi` through `ui_line()` (terminal or window).

### Files and images

`/send PATH` (or the *Send file…* button) opens the file and sends FILE_START
to every peer. After that the peer's socket is polled for `POLLOUT` as well,
and each time it is writable one FILE_CHUNK of 16 KiB is sent. So a big file
is interleaved with chat messages instead of freezing the chat. At end of file
FILE_END carries the total size and a 64-bit FNV-1a checksum.

The receiver saves into `received/`, keeps only the base name of the file
(a name like `../../.bashrc` becomes `.bashrc` inside `received/`), checks
that each chunk's offset is exactly where the previous chunk ended, and at the
end compares size and checksum. A mismatch or a peer that leaves mid-transfer
deletes the partial file. Verify with `cmp original received/name` or
`sha256sum`.

### GUI

`chat-gui` uses two threads because GTK has its own main loop:

* **GTK main thread** draws the window. *Send*, Enter, *Send file…* and
  closing the window each write one text line (`hi`, `/send PATH`, `/quit`)
  into a pipe.
* **chat thread** runs the unchanged `chat_run()` with the pipe's read end as
  its input descriptor.
* GTK widgets may only be touched from the main thread, so `ui_line()` (called
  on the chat thread) passes a copy of the text to `g_idle_add()`, and the main
  thread appends it to the window.

### Errors and shutdown

* `SIGPIPE` is ignored: writing to a peer that vanished returns −1, and that
  peer is dropped.
* Ctrl+C sets a flag (`volatile sig_atomic_t`); `poll()` returns `EINTR`, the
  loop exits, sends BYE to everybody and closes all sockets.
* A peer that closes, crashes (`kill -9`) or sends a bad frame is removed:
  socket closed, open files closed, `*** bob left (...)` printed once.
* End of input (Ctrl+D) stops reading the keyboard but keeps the chat running.
* `connect()` has a 1.5 s timeout so an unreachable address never freezes the
  loop.

## Testing

```sh
make debug            # AddressSanitizer build
valgrind --leak-check=full ./chat --nick a
ss -tnp | grep chat   # 3 programs on one machine -> 6 lines = 3 connections
sudo tcpdump -i any -A udp port 47474   # see the beacons
```
