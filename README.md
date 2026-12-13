# TFTP Client-Server Implementation in C

A complete implementation of the **Trivial File Transfer Protocol (TFTP)** in C, following **RFC 1350** with extensions from **RFC 2347** and **RFC 7440**.

This project implements a fully functional TFTP client and server with support for large file transfers, concurrent connections, and optimized pipelining.

---

## 📋 Table of Contents

- [Features](#-features)
- [Project Structure](#-project-structure)
- [Requirements](#-requirements)
- [Installation](#-installation)
- [Usage](#-usage)
  - [Server](#server)
  - [Client](#client)
- [Protocol Extensions](#-protocol-extensions)
- [Testing](#-testing)
- [Security Features](#-security-features)
- [Technical Details](#-technical-details)
- [References](#-references)

---

## ✨ Features

### Core TFTP Protocol (RFC 1350)
- ✅ **RRQ** (Read Request) - Download files from server
- ✅ **WRQ** (Write Request) - Upload files to server
- ✅ **DATA** packets (512-byte blocks)
- ✅ **ACK** packets (acknowledgments)
- ✅ **ERROR** packets (error handling)

### Advanced Features
- 🔒 **Concurrent access control** - Thread-safe file locking (read-write locks)
- 📦 **Bigfile option** - Transfer files larger than 32 MB
- 🚀 **Windowsize option** (RFC 7440) - Pipelined transfers for better performance
- 🔄 **Robust retransmission** - Configurable timeouts and retry logic
- 🛡️ **Security** - Path traversal prevention, filename validation
- 🧵 **Multi-threaded server** - Handle multiple clients simultaneously

---

## 📁 Project Structure

```
tftp-client-server/
│
├── include/
│   ├── tftp.h              # Protocol definitions and structures
│   └── net.h               # Network utilities
│
├── src/
│   ├── client/
│   │   ├── main.c          # Client entry point
│   │   └── client_fsm.c    # Client state machine
│   │
│   ├── server/
│   │   ├── main.c          # Server entry point
│   │   └── tftp_server.c   # Server transfer logic
│   │
│   └── common/
│       ├── net.c           # Socket operations
│       ├── util.c          # Utilities
│       └── tftp_packet.c   # Packet encoding/decoding
│
├── build/                  # Compiled binaries
├── tests/                  # Test files
├── TFTP_FILES/             # Default folder served by the server
├── rfc/                    # Bigfile option draft
├── Makefile
└── README.md
```

---

## 🔧 Requirements

- **Operating System**: Linux / macOS / Unix-like
- **Compiler**: GCC or Clang (C11 support)
- **Libraries**: 
  - POSIX threads (`pthread`)
  - Standard C library

---

## 🚀 Installation

### Clone the repository

```bash
git clone https://github.com/GhilesDjennad/tftp-client-server.git
cd tftp-client-server
```

### Build the project

```bash
make clean
make all
```

This generates:
```
build/tftp_server
build/tftp_client
```

---

## 💻 Usage

### Server

Start the TFTP server:

```bash
./build/tftp_server [port] [root_dir]
```

Both arguments are optional. By default, the server listens on port 69 (which usually requires root privileges on Linux) and serves the `./TFTP_FILES` folder.

**Example:**
```bash
./build/tftp_server 6969 /path/to/files
```

---

### Client

#### Download a file (GET)

```bash
./build/tftp_client get <server_ip> <remote_file> <local_file> <port> [options]
```

**Example:**
```bash
./build/tftp_client get 127.0.0.1 remote.txt local.txt 6969
```

#### Upload a file (PUT)

```bash
./build/tftp_client put <server_ip> <local_file> <remote_file> <port> [options]
```

**Example:**
```bash
./build/tftp_client put 127.0.0.1 local.txt remote.txt 6969
```

#### Client Options

| Option          | Description                              |
|-----------------|------------------------------------------|
| `--bigfile`     | Enable large file support (>32 MB)       |
| `--windowsize N`| Set pipeline window size (1-16)          |

**Examples with options:**

```bash
# Large file transfer
./build/tftp_client get 127.0.0.1 bigfile.bin output.bin 6969 --bigfile

# Optimized transfer with pipelining
./build/tftp_client get 127.0.0.1 file.bin output.bin 6969 --windowsize 8

# Combined options
./build/tftp_client get 127.0.0.1 huge.bin output.bin 6969 --bigfile --windowsize 16
```

---

## 🔌 Protocol Extensions

### 1. Bigfile Option

**Problem:** Standard TFTP uses 16-bit block numbers, limiting transfers to:
```
65535 blocks × 512 bytes = ~32 MB
```

**Solution:** The bigfile option implements block number rollover, allowing unlimited file sizes.

**How it works:**
1. Client includes `bigfile = 1` in RRQ/WRQ
2. Server responds with OACK
3. Block numbers roll over from 65535 to 1

**Usage:**
```bash
./build/tftp_client get 127.0.0.1 large.iso output.iso 6969 --bigfile
```

---

### 2. Windowsize Option (RFC 7440)

**Problem:** Stop-and-wait is inefficient:
```
DATA(1) → ACK(1) → DATA(2) → ACK(2) → ...
```

**Solution:** Pipeline multiple DATA packets before waiting for ACK.

**Example with windowsize = 4:**
```
DATA(1)
DATA(2)
DATA(3)
DATA(4)
    ↓
 ACK(4)
```

**Benefits:**
- 🚀 Reduced latency
- 📈 Higher throughput
- ⚡ Better performance on high-latency networks

---

### 3. Concurrent Access Control

The server uses **read-write locks** (pthread_rwlock) for safe concurrent access:

| Scenario                  | Behavior         |
|---------------------------|------------------|
| Multiple reads (GET)      | ✅ Allowed       |
| Read + Write              | ❌ Blocked       |
| Multiple writes (PUT)     | ❌ Blocked       |

**Implementation:**
- One `pthread_rwlock_t` per file (dynamic allocation)
- Read lock for GET operations
- Write lock for PUT operations

---

## 🧪 Testing

### Prepare test files

```bash
mkdir -p /tmp/tftp_root

# Small text file
echo "Hello TFTP!" > /tmp/tftp_root/small.txt

# Medium binary file (600 KB)
dd if=/dev/urandom of=/tmp/tftp_root/medium.bin bs=1024 count=600

# Large file (40 MB - requires bigfile)
dd if=/dev/urandom of=/tmp/tftp_root/large.bin bs=1M count=40
```

### Start the server

In a separate terminal, serve this folder on port 6969:

```bash
./build/tftp_server 6969 /tmp/tftp_root
```

---

### Test GET operation

```bash
./build/tftp_client get 127.0.0.1 small.txt downloaded.txt 6969
diff /tmp/tftp_root/small.txt downloaded.txt && echo "GET test passed"
```

---

### Test PUT operation

```bash
echo "Upload test" > upload.txt
./build/tftp_client put 127.0.0.1 upload.txt uploaded.txt 6969
diff upload.txt /tmp/tftp_root/uploaded.txt && echo "PUT test passed"
```

---

### Test Bigfile option

```bash
./build/tftp_client get 127.0.0.1 large.bin output.bin 6969 --bigfile
cmp /tmp/tftp_root/large.bin output.bin && echo "Bigfile test passed"
```

---

### Test Windowsize option

```bash
./build/tftp_client get 127.0.0.1 medium.bin output.bin 6969 --windowsize 8
cmp /tmp/tftp_root/medium.bin output.bin && echo "Windowsize test passed"
```

---

### Test concurrent access

```bash
# Two downloads of the same file at the same time
./build/tftp_client get 127.0.0.1 large.bin out1.bin 6969 --bigfile --windowsize 4 &
./build/tftp_client get 127.0.0.1 large.bin out2.bin 6969 --bigfile --windowsize 4 &

# Wait for both to finish, then check the files
wait
cmp /tmp/tftp_root/large.bin out1.bin && cmp /tmp/tftp_root/large.bin out2.bin && echo "Concurrent GET test passed"
```

---

## 🔐 Security Features

- ✅ **Filename validation** - Rejects unsafe paths (`.., /`, etc.)
- ✅ **Path traversal prevention** - Cannot access files outside root directory
- ✅ **Unknown TID detection** - Rejects packets from wrong sources
- ✅ **Access control** - Read-only or write-only modes configurable

---

## 📚 Technical Details

### Protocol Flow

#### GET (Read Request)
```
Client                    Server
   |                         |
   |--- RRQ(filename) ------>|
   |<---- OACK (options) ----|  (if options negotiated)
   |---- ACK(0) ------------>|
   |<---- DATA(1) -----------|
   |---- ACK(1) ------------>|
   |<---- DATA(2) -----------|
   |---- ACK(2) ------------>|
   |         ...             |
   |<---- DATA(N) <512 ------|  (last block)
   |---- ACK(N) ------------>|
```

#### PUT (Write Request)
```
Client                    Server
   |                         |
   |--- WRQ(filename) ------>|
   |<---- OACK (options) ----|  (if options negotiated)
   |---- DATA(1) ----------->|
   |<---- ACK(1) ------------|
   |---- DATA(2) ----------->|
   |<---- ACK(2) ------------|
   |         ...             |
   |---- DATA(N) <512 ------>|  (last block)
   |<---- ACK(N) ------------|
```

---

### Error Codes

| Code | Name                  | Description                   |
|------|-----------------------|-------------------------------|
| 0    | Not defined           | See error message             |
| 1    | File not found        | Requested file doesn't exist  |
| 2    | Access violation      | Permission denied             |
| 3    | Disk full             | No space left on device       |
| 4    | Illegal operation     | Invalid TFTP operation        |
| 5    | Unknown transfer ID   | Wrong source port             |
| 6    | File already exists   | Cannot overwrite              |

---

## 📖 References

- [RFC 1350](https://www.rfc-editor.org/rfc/rfc1350) - The TFTP Protocol (Revision 2)
- [RFC 2347](https://www.rfc-editor.org/rfc/rfc2347) - TFTP Option Extension
- [RFC 7440](https://www.rfc-editor.org/rfc/rfc7440) - TFTP Windowsize Option

---

## 👨‍💻 Author

**Ghiles Djennad**
