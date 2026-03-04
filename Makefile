# =========================
# Compiler & flags
# =========================
CC      = gcc
CFLAGS  = -Wall -Wextra -g -Iinclude -pthread

# =========================
# Dossiers
# =========================
SRC_COMMON = src/common
SRC_CLIENT = src/client
SRC_SERVER = src/server
BUILD      = build

# =========================
# Sources communes
# =========================
COMMON_SRC = \
	$(SRC_COMMON)/net.c \
	$(SRC_COMMON)/tftp_packet.c \
	$(SRC_COMMON)/util.c

# =========================
# Client
# =========================
CLIENT_SRC = \
	$(SRC_CLIENT)/main.c \
	$(SRC_CLIENT)/client_fsm.c \
	$(COMMON_SRC)

CLIENT_BIN = $(BUILD)/tftp_client

# =========================
# Serveur
# =========================
SERVER_SRC = \
	$(SRC_SERVER)/main.c \
	$(SRC_SERVER)/tftp_server.c \
	$(COMMON_SRC)

SERVER_BIN = $(BUILD)/tftp_server

# =========================
# Règles
# =========================
all: $(CLIENT_BIN) $(SERVER_BIN)

$(CLIENT_BIN): $(CLIENT_SRC)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $^ -o $@

$(SERVER_BIN): $(SERVER_SRC)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $^ -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean

