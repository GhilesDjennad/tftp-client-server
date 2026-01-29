# TFTP Client/Server in C

A simple implementation of a TFTP (Trivial File Transfer Protocol) client and server, as defined in RFC 1350. This project provides a `tftp_server` to handle read (RRQ) and write (WRQ) requests, and a `tftp_client` to download and upload files.

## Project Structure

```
.
├── Makefile              # Build script for the project
├── README.md             # This file
├── build/                # Directory for compiled binaries
│   ├── tftp_client
│   └── tftp_server
├── include/              # Header files
│   ├── net.h
│   └── tftp.h
├── src/                  # Source code
│   ├── client/           # Client-specific code
│   ├── common/           # Code shared between client and server
│   └── server/           # Server-specific code
└── TFTP_FILES/           # Default root directory for the server
```

## Prerequisites

To build and run this project, you will need:
*   `gcc` (GNU Compiler Collection)
*   `make`

## Compilation

1.  **Build the client and server:**
    Run the `make` command in the root directory. This will compile the source files and create the executables in the `build/` directory.

    ```sh
    make
    ```
    or
    ```sh
    make all
    ```

2.  **Clean the build files:**
    To remove the `build/` directory and all compiled files, you can use:

    ```sh
    make clean
    ```

## Usage

### TFTP Server

The server can be launched with an optional port number and root directory.

*   `port`: The UDP port to listen on. Defaults to `69`.
*   `root_dir`: The root directory for file transfers. Defaults to `./TFTP_FILES`.

**Syntax:**
```sh
./build/tftp_server [port] [root_dir]
```

**Examples:**

*   Run the server with default settings (port 69, root `./TFTP_FILES`):
    ```sh
    ./build/tftp_server
    ```

*   Run the server on a custom port (e.g., 6969):
    ```sh
    ./build/tftp_server 6969
    ```

*   Run the server on a custom port and with a custom root directory:
    ```sh
    ./build/tftp_server 6969 /path/to/my/files
    ```

The server will print a message indicating which port it is listening on.

### TFTP Client

The client can be used to `get` (download) or `put` (upload) files.

**Note:** If a port is specified, this client is hardcoded to only allow port `6969`. If no port is specified, it defaults to the standard TFTP port `69`.

#### `get` command

Downloads a file from the server.

**Syntax:**
```sh
./build/tftp_client get <server_ip> <remote_file> [local_file] [port]
```
*   `server_ip`: IP address of the TFTP server.
*   `remote_file`: Name of the file to download from the server.
*   `local_file` (optional): Name to save the file as locally. If omitted, the `remote_file` name is used.
*   `port` (optional): Server port. Defaults to `69`.

**Examples:**

*   Download `test.txt` from a server at `127.0.0.1` (on port 6969):
    ```sh
    # Make sure a file named 'test.txt' exists in the server's root directory
    echo "This is a test file." > TFTP_FILES/test.txt

    # Run the server in the background
    ./build/tftp_server 6969 &

    # Request the file
    ./build/tftp_client get 127.0.0.1 test.txt 6969
    ```

*   Download `test.txt` and save it as `downloaded_file.txt`:
    ```sh
    ./build/tftp_client get 127.0.0.1 test.txt downloaded_file.txt 6969
    ```

#### `put` command

Uploads a file to the server.

**Syntax:**
```sh
./build/tftp_client put <server_ip> <local_file> [remote_file] [port]
```
*   `server_ip`: IP address of the TFTP server.
*   `local_file`: Name of the file to upload from your local machine.
*   `remote_file` (optional): Name to save the file as on the server. If omitted, the `local_file` name is used.
*   `port` (optional): Server port. Defaults to `69`.

**Examples:**

*   Create a local file to upload:
    ```sh
    echo "This file will be uploaded." > my_file_to_upload.txt
    ```

*   Upload `my_file_to_upload.txt` to the server at `127.0.0.1` (on port 6969):
    ```sh
    # Make sure the server is running
    # ./build/tftp_server 6969 &

    ./build/tftp_client put 127.0.0.1 my_file_to_upload.txt 6969
    ```
    You can verify the upload by checking the server's root directory (`TFTP_FILES`).

*   Upload `my_file_to_upload.txt` and name it `uploaded_on_server.txt` on the server:
    ```sh
    ./build/tftp_client put 127.0.0.1 my_file_to_upload.txt uploaded_on_server.txt 6969
    ```
