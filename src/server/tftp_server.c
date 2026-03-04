#define _XOPEN_SOURCE 600

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdbool.h>
#include <pthread.h>

#include "tftp.h"
#include "net.h"

/* Variables globales pour la liste chaînée des rwlocks par fichier */
static tftp_file_lock_entry_t *file_locks_head = NULL;
static pthread_mutex_t file_locks_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Fonction pour obtenir ou créer un rwlock pour un fichier donné */
pthread_rwlock_t* tftp_get_file_lock(const char *filename)
{
    pthread_mutex_lock(&file_locks_mutex);

    /* Parcourir la liste pour voir si ce fichier a déjà un rwlock */
    tftp_file_lock_entry_t *current = file_locks_head;
    while (current) {
        if (strcmp(current->filename, filename) == 0) {
            pthread_mutex_unlock(&file_locks_mutex);
            return &current->rwlock;
        }
        current = current->next;
    }

    /* Pas trouvé, créer une nouvelle entrée */
    tftp_file_lock_entry_t *new_entry = malloc(sizeof(tftp_file_lock_entry_t));
    if (!new_entry) {
        pthread_mutex_unlock(&file_locks_mutex);
        return NULL;
    }

    /* Initialiser la nouvelle entrée */
    strncpy(new_entry->filename, filename, TFTP_MAX_FILENAME - 1);
    new_entry->filename[TFTP_MAX_FILENAME - 1] = '\0';
    pthread_rwlock_init(&new_entry->rwlock, NULL);
    
    /* Insérer en tête de liste */
    new_entry->next = file_locks_head;
    file_locks_head = new_entry;

    pthread_mutex_unlock(&file_locks_mutex);
    return &new_entry->rwlock;
}

/* Helper: libère un rwlock et affiche un message de log */
static void tftp_release_file_lock(pthread_rwlock_t *lock, const char *filename, const char *op)
{
    if (!lock) return;
    pthread_rwlock_unlock(lock);
    printf("[%s] verrou libéré: fichier '%s' thread %lu\n", op, filename, (unsigned long)pthread_self());
    fflush(stdout);
}

#ifndef TFTP_MAX_WINDOW
#define TFTP_MAX_WINDOW 16
#endif

static int clamp_windowsize_s(int w)
{
    if (w < 1) return 1;
    if (w > TFTP_MAX_WINDOW) return TFTP_MAX_WINDOW;
    return w;
}

/* -------------------- Window/pipeline helpers for RRQ (server-side) -------------------- */
typedef struct {
    uint16_t block;
    size_t   len;
    uint8_t  pkt[4 + TFTP_BLOCK_SIZE];
    int      eof;   /* 1 si ce bloc est le dernier (data_len < 512) */
    int      used;  /* 1 si slot occupée */
} win_slot_t;

/* Forward declarations to avoid implicit declaration warnings when helpers are defined before these functions */
static int send_pkt(int sock, const struct sockaddr_in *dst, const uint8_t *buf, size_t len);
static uint16_t next_block(uint16_t cur, bool bigfile_enabled);

static int server_block_in_range(uint16_t base, uint16_t next_send, uint16_t b, bool bigfile_enabled)
{
    uint16_t cur = base;
    while (cur != next_send) {
        if (cur == b) return 1;
        cur = next_block(cur, bigfile_enabled);
    }
    return 0;
}

static int server_inflight_count(uint16_t base, uint16_t next_send, bool bigfile_enabled)
{
    int c = 0;
    uint16_t cur = base;
    while (cur != next_send) {
        c++;
        cur = next_block(cur, bigfile_enabled);
        if (c > 100000) break;
    }
    return c;
}

static int server_win_store(win_slot_t *win, int win_cap,
                           uint16_t block, const uint8_t *pkt, size_t len, int eof_flag)
{
    for (int i = 0; i < win_cap; i++) {
        if (!win[i].used) {
            win[i].used = 1;
            win[i].block = block;
            win[i].len = len;
            memcpy(win[i].pkt, pkt, len);
            win[i].eof = eof_flag;
            return 0;
        }
    }
    return -1;
}

static void server_win_clear_acked(win_slot_t *win, int win_cap,
                                  uint16_t base, uint16_t ack, bool bigfile_enabled)
{
    uint16_t cur = base;
    uint16_t end = next_block(ack, bigfile_enabled);
    while (cur != end) {
        for (int i = 0; i < win_cap; i++) {
            if (win[i].used && win[i].block == cur) {
                win[i].used = 0;
                break;
            }
        }
        cur = next_block(cur, bigfile_enabled);
    }
}

static void server_win_resend_from_base(const tftp_server_cfg_t *cfg,
                                       const struct sockaddr_in *client,
                                       win_slot_t *win, int win_cap,
                                       uint16_t base, uint16_t next_send,
                                       bool bigfile_enabled, int sess_sock)
{
    uint16_t cur = base;
    while (cur != next_send) {
        for (int i = 0; i < win_cap; i++) {
            if (win[i].used && win[i].block == cur) {
                (void)send_pkt(sess_sock, client, win[i].pkt, win[i].len);
                break;
            }
        }
        cur = next_block(cur, bigfile_enabled);
    }
}

/* -------------------------------------------------------------------------------------------------------- */

static int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_family == b->sin_family &&
           a->sin_port == b->sin_port &&
           a->sin_addr.s_addr == b->sin_addr.s_addr;
}

static int send_pkt(int sock, const struct sockaddr_in *dst, const uint8_t *buf, size_t len)
{
    /* Debug: log send details */
    fprintf(stderr, "DEBUG: send_pkt sock=%d len=%zu to %s:%d\n", sock, len,
            inet_ntoa(dst->sin_addr), ntohs(dst->sin_port));
    /* Utilise sendto pour envoyer les données 'buf' de longueur 'len' à l'adresse 'dst'. */
    ssize_t s = sendto(sock, buf, len, 0, (const struct sockaddr*)dst, sizeof(*dst));
    if (s < 0) {
        perror("sendto");
    }
    /* Retourne 0 si la taille envoyée correspond à la taille attendue, sinon -1. */
    return (s == (ssize_t)len) ? 0 : -1;
}

static void send_error(int sock, const struct sockaddr_in *dst, tftp_errcode_t code, const char *msg)
{
    uint8_t epkt[256];
    int elen = tftp_build_error(epkt, sizeof(epkt), code, msg);
    if (elen > 0) (void)send_pkt(sock, dst, epkt, (size_t)elen);
}

static int build_path(char *out, size_t out_len, const char *root, const char *filename)
{
    if (!out || !root || !filename) return -1;

    size_t rl = strlen(root);
    if (rl > 0 && root[rl - 1] == '/')
        return (snprintf(out, out_len, "%s%s", root, filename) < (int)out_len) ? 0 : -1;
    else
        return (snprintf(out, out_len, "%s/%s", root, filename) < (int)out_len) ? 0 : -1;
}

/* ---------- ---------- ---------- */
static uint16_t next_block(uint16_t cur, bool bigfile_enabled){
    return bigfile_enabled ? tftp_bigfile_next(cur) : tftp_std_next(cur);
}

static uint16_t prev_expected(uint16_t expected, bool bigfile_enabled)
{
    if (!bigfile_enabled) return (uint16_t)(expected - 1);
    return tftp_bigfile_prev_expected(expected);
}

static int server_send_oack_and_wait_ack0(const tftp_server_cfg_t *cfg,
                                         int sess_sock,
                                         const struct sockaddr_in *client,
                                         bool bigfile_enabled,
                                         int window,
                                         bool windowsize_enabled)
{
    if (!cfg || sess_sock < 0 || !client) return -1;

    /* Construire la liste d'options à renvoyer dans OACK */
    tftp_option_kv_t oopts[2];
    size_t nopts = 0;
    memset(oopts, 0, sizeof(oopts));

    if (bigfile_enabled) {
        strncpy(oopts[nopts].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(oopts[nopts].val, "1", TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    if (windowsize_enabled) {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%d", window);

        strncpy(oopts[nopts].key, "windowsize", TFTP_MAX_OPT_KEY - 1);
        strncpy(oopts[nopts].val, tmp, TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    /* Si aucune option à négocier => rien à faire */
    if (nopts == 0) return 0;

    /* Construire le paquet OACK */
    uint8_t oack[256];
    int olen = tftp_build_oack(oack, sizeof(oack), oopts, nopts);
    if (olen < 0) return -1;

    /* Mémoriser le dernier paquet envoyé pour retransmission */
    uint8_t last_sent[256];
    memcpy(last_sent, oack, (size_t)olen);
    size_t last_len = (size_t)olen;

    int retries = 0;

    /* Envoyer OACK une première fois */
    fprintf(stderr, "DEBUG: Sending OACK with %zu options\n", nopts);
    if (send_pkt(sess_sock, client, last_sent, last_len) < 0) return -1;

    /* Attendre ACK(0) */
    while (1) {
        uint8_t rbuf[600];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);

        ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0,
                             (struct sockaddr*)&from, &fl);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                retries++;
                if (retries > cfg->max_retries) return -1;
                /* Retransmettre OACK */
                fprintf(stderr, "DEBUG: retransmit OACK attempt %d\n", retries);
                (void)send_pkt(sess_sock, client, last_sent, last_len);
                continue;
            }
            return -1;
        }

        /* Si autre TID => erreur Unknown transfer ID */
        if (!same_peer(&from, client)) {
            send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
            continue;
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;

        if (pv.opcode == TFTP_OP_ERROR) return -1;

        /* Le client doit répondre ACK(0) après un OACK */
        if (pv.opcode == TFTP_OP_ACK && pv.block == 0) {
            fprintf(stderr, "DEBUG: Received ACK(0) for OACK\n");
            return 0;
        }
    }
}
/* ---------- ---------- ---------- */

static int serve_rrq(const tftp_server_cfg_t *cfg, int sess_sock, const struct sockaddr_in *client, 
                     const char *filename, bool bigfile_enabled, bool windowsize_enabled, int window)
{
    char path[1024];
    if (build_path(path, sizeof(path), cfg->root_dir, filename) < 0) {
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Path too long");
        return -1;
    }

    /* Acquérir le verrou en lecture pour ce fichier */
    /* Debug: options négociées/sollicitées */
    fprintf(stderr, "DEBUG: serve_rrq filename=%s bigfile=%d windowsize_enabled=%d window=%d\n",
        filename, bigfile_enabled, windowsize_enabled, window);
    pthread_rwlock_t *file_lock = tftp_get_file_lock(filename);
    if (!file_lock) {
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Internal error");
        return -1;
    }

    int rc = pthread_rwlock_tryrdlock(file_lock);
    if (rc == EBUSY) {
        printf("[RRQ] attente: fichier '%s' verrouillé en écriture, thread %lu attend...\n",
            filename, (unsigned long)pthread_self());
        fflush(stdout);
        rc = pthread_rwlock_rdlock(file_lock);
    }

    if (rc != 0) {
        errno = rc;
        perror("pthread_rwlock_rdlock");
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Lock failed");
        return -1;
    }

    printf("[RRQ] verrou lecture acquis: fichier '%s' thread %lu\n",
        filename, (unsigned long)pthread_self());
    fflush(stdout);

    FILE *f = fopen(path, "rb");
    if (!f) {
        tftp_release_file_lock(file_lock, filename, "RRQ");
        if(errno == EACCES){
          send_error(sess_sock, client, TFTP_ERR_ACCESS_VIOLATION, "Cannot read file");
        } else {
          send_error(sess_sock, client, TFTP_ERR_FILE_NOT_FOUND, "File not found");
        }
        return -1;
    }

    if (bigfile_enabled || windowsize_enabled) {
        if (server_send_oack_and_wait_ack0(cfg, sess_sock, client, bigfile_enabled, window, windowsize_enabled) < 0) {
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "RRQ");
            return -1;
        }
    }

    /* Debug: show client and local session ports before sending DATA */
    {
        struct sockaddr_in local;
        socklen_t llen = sizeof(local);
        if (getsockname(sess_sock, (struct sockaddr*)&local, &llen) == 0) {
            fprintf(stderr, "DEBUG: sess local addr=%s port=%d -> client addr=%s port=%d\n",
                    inet_ntoa(local.sin_addr), ntohs(local.sin_port),
                    inet_ntoa(client->sin_addr), ntohs(client->sin_port));
        } else {
            perror("getsockname");
        }
    }

    /* Implement windowed/pipelined send for RRQ when windowsize is enabled */
    int win_cap = windowsize_enabled ? clamp_windowsize_s(window) : 1;

    win_slot_t win[TFTP_MAX_WINDOW];
    memset(win, 0, sizeof(win));

    uint16_t base = 1;        /* premier bloc non acquitté */
    uint16_t next_send = 1;   /* prochain bloc à envoyer */
    int eof_sent = 0;
    uint16_t eof_block = 0;
    int retries = 0;

    /* file reads are sequential: we read ahead as we send */
    while (1) {
        /* Remplir la fenêtre */
        while (!eof_sent) {
            int inflight = server_inflight_count(base, next_send, bigfile_enabled);
            if (inflight >= win_cap) break;

            uint8_t data[TFTP_BLOCK_SIZE];
            size_t rd = fread(data, 1, TFTP_BLOCK_SIZE, f);
            if (ferror(f)) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "RRQ");
                send_error(sess_sock, client, TFTP_ERR_UNDEF, "Read error");
                return -1;
            }

            uint8_t dpkt[4 + TFTP_BLOCK_SIZE];
            int dlen = tftp_build_data(dpkt, sizeof(dpkt), next_send, data, rd);
            fprintf(stderr, "DEBUG: build DATA block=%u rd=%zu dlen=%d\n", (unsigned)next_send, rd, dlen);
            if (dlen < 0) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "RRQ");
                send_error(sess_sock, client, TFTP_ERR_UNDEF, "Build DATA failed");
                return -1;
            }

            if (send_pkt(sess_sock, client, dpkt, (size_t)dlen) < 0) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "RRQ");
                return -1;
            }
            fprintf(stderr, "DEBUG: sent DATA block=%u len=%d to %s:%d\n", (unsigned)next_send, dlen,
                    inet_ntoa(client->sin_addr), ntohs(client->sin_port));

            if (server_win_store(win, TFTP_MAX_WINDOW, next_send, dpkt, (size_t)dlen, (rd < TFTP_BLOCK_SIZE)) < 0) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "RRQ");
                send_error(sess_sock, client, TFTP_ERR_UNDEF, "Internal error");
                return -1;
            }

            if (rd < TFTP_BLOCK_SIZE) {
                eof_sent = 1;
                eof_block = next_send;
            }

            next_send = next_block(next_send, bigfile_enabled);
        }

        /* Attendre ACK(s) */
        uint8_t rbuf[600];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);

        ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0, (struct sockaddr*)&from, &fromlen);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                retries++;
                if (retries > cfg->max_retries) {
                    fclose(f);
                    tftp_release_file_lock(file_lock, filename, "RRQ");
                    return -1;
                }
                /* Retransmettre la fenêtre en vol */
                server_win_resend_from_base(cfg, client, win, TFTP_MAX_WINDOW, base, next_send, bigfile_enabled, sess_sock);
                continue;
            }
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "RRQ");
            return -1;
        }

        if (!same_peer(&from, client)) {
            send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
            continue;
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;

        if (pv.opcode == TFTP_OP_ERROR) {
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "RRQ");
            return -1;
        }

        if (pv.opcode != TFTP_OP_ACK) continue;

        /* Si ACK pour un bloc dans la fenêtre, on libère les slots jusqu'à cet ACK */
        if (server_block_in_range(base, next_send, pv.block, bigfile_enabled)) {
            server_win_clear_acked(win, TFTP_MAX_WINDOW, base, pv.block, bigfile_enabled);
            base = next_block(pv.block, bigfile_enabled);
            retries = 0;
            if (eof_sent && pv.block == eof_block) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "RRQ");
                return 0;
            }
        }

        /* sinon ACK inattendu -> ignore */
    }
}

static int serve_wrq(const tftp_server_cfg_t *cfg, int sess_sock, const struct sockaddr_in *client, 
                     const char *filename, bool bigfile_enabled, bool windowsize_enabled, int window)
{
    char path[1024];
    if (build_path(path, sizeof(path), cfg->root_dir, filename) < 0) {
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Path too long");
        return -1;
    }

    /* Acquérir le verrou en écriture pour ce fichier */
        /* Debug: options négociées/sollicitées */
        fprintf(stderr, "DEBUG: serve_wrq filename=%s bigfile=%d windowsize_enabled=%d window=%d\n",
                filename, bigfile_enabled, windowsize_enabled, window);
    pthread_rwlock_t *file_lock = tftp_get_file_lock(filename);
    if (!file_lock) {
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Internal error");
        return -1;
    }

    int rc = pthread_rwlock_trywrlock(file_lock);
    if (rc == EBUSY) {
        printf("[WRQ] attente: fichier '%s' est déjà verrouillé, thread %lu attend...\n",
            filename, (unsigned long)pthread_self());
        fflush(stdout);
        rc = pthread_rwlock_wrlock(file_lock);
    }

    if (rc != 0) {
        errno = rc;
        perror("pthread_rwlock_wrlock");
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Lock failed");
        return -1;
    }

    printf("[WRQ] verrou acquis: fichier '%s' thread %lu\n",
        filename, (unsigned long)pthread_self());
    fflush(stdout);

    FILE *f = fopen(path, "wb");
    if (!f) {
        tftp_release_file_lock(file_lock, filename, "WRQ");
        send_error(sess_sock, client, TFTP_ERR_ACCESS_VIOLATION, "Cannot write file");
        return -1;
    }

    uint8_t last_resp[256];
    size_t last_resp_len = 0;
    int retries = 0;

    uint16_t expected = 1;

    /* OACK/ACK0 */
    if (bigfile_enabled || windowsize_enabled) {
        tftp_option_kv_t oopts[2];
        size_t nopts = 0;
        memset(oopts, 0, sizeof(oopts));

        if (bigfile_enabled) {
            strncpy(oopts[nopts].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
            strncpy(oopts[nopts].val, "1", TFTP_MAX_OPT_VAL - 1);
            nopts++;
        }

        if (windowsize_enabled) {
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%d", window);
            strncpy(oopts[nopts].key, "windowsize", TFTP_MAX_OPT_KEY - 1);
            strncpy(oopts[nopts].val, tmp, TFTP_MAX_OPT_VAL - 1);
            nopts++;
        }

        int olen = tftp_build_oack(last_resp, sizeof(last_resp), oopts, nopts);
        if (olen < 0) {
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "WRQ");
            remove(path);
            return -1;
        }

        last_resp_len = (size_t)olen;
        (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
    } else {
        int alen = tftp_build_ack(last_resp, sizeof(last_resp), 0);
        if (alen < 0) {
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "WRQ");
            remove(path);
            return -1;
        }
        last_resp_len = (size_t)alen;
        (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
    }

    while (1) {
        uint8_t rbuf[4 + TFTP_BLOCK_SIZE];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);

        ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0,
                             (struct sockaddr*)&from, &fromlen);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                retries++;
                if (retries > cfg->max_retries) {
                    fclose(f);
                    tftp_release_file_lock(file_lock, filename, "WRQ");
                    remove(path);
                    return -1;
                }
                (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
                continue;
            }

            fclose(f);
            tftp_release_file_lock(file_lock, filename, "WRQ");
            remove(path);
            return -1;
        }

        if (!same_peer(&from, client)) {
            send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
            continue;
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;
        printf("Bloc %u reçu\n", (unsigned)pv.block);

        if (pv.opcode == TFTP_OP_ERROR) {
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "WRQ");
            remove(path);
            return -1;
        }

        if (pv.opcode != TFTP_OP_DATA) continue;

        /* Enforce never using DATA bloc 0 */
        if(pv.block == 0) continue;

        if(pv.block == expected){
            if(pv.data_len > 0){
                size_t w = fwrite(pv.data, 1, pv.data_len, f);
                if(w != pv.data_len){
                    fclose(f);
                    tftp_release_file_lock(file_lock, filename, "WRQ");
                    send_error(sess_sock, client, TFTP_ERR_DISK_FULL, "Write failed");
                    remove(path);
                    return -1;
                }
            }

            uint8_t ack[4];
            int ackn = tftp_build_ack(ack, sizeof(ack), pv.block);
            if (ackn < 0) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "WRQ");
                remove(path);
                return -1;
            }

            memcpy(last_resp, ack, (size_t)ackn);
            last_resp_len = (size_t)ackn;
            (void)send_pkt(sess_sock, client, last_resp, last_resp_len);

            retries = 0;
            expected = next_block(expected, bigfile_enabled);
            if (pv.data_len < TFTP_BLOCK_SIZE) {
                fclose(f);
                tftp_release_file_lock(file_lock, filename, "WRQ");
                return 0;
            }
        } else {
            uint16_t prev = prev_expected(expected, bigfile_enabled);
            if(pv.block == prev){
                (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
            }
        }
    }
}

/* Fonction exécutée par chaque thread pour gérer un client */
static void* handle_client_thread(void *arg)
{
    tftp_client_thread_args_t *args = (tftp_client_thread_args_t*)arg;
    
    int sess_sock = args->sess_sock;
    struct sockaddr_in client = args->client_addr;
    tftp_packet_view_t pv = args->request;
    const tftp_server_cfg_t *cfg = args->cfg;

    bool want_bigfile = args->want_bigfile;
    bool want_windowsize = args->want_windowsize;
    int windowsize_value = args->windowsize_value;
    
    free(args);

    int window = want_windowsize ? clamp_windowsize_s(windowsize_value) : 1;
    bool bigfile_enabled = want_bigfile;
    
    if (pv.opcode == TFTP_OP_RRQ) {
        printf("RRQ reçu\n");
        (void)serve_rrq(cfg, sess_sock, &client, pv.filename, bigfile_enabled, want_windowsize, window);
    }
    else if (pv.opcode == TFTP_OP_WRQ) {
        printf("WRQ reçu\n");
        (void)serve_wrq(cfg, sess_sock, &client, pv.filename, bigfile_enabled, want_windowsize, window);
    }
    else {
        send_error(sess_sock, &client, TFTP_ERR_ILLEGAL_OP, "Unsupported operation");
    }
    
    close(sess_sock);
    return NULL;
}

int tftp_server_run(const tftp_server_cfg_t *cfg)
{
    if (!cfg || cfg->sockfd < 0 || !cfg->root_dir) return -1;

    while (1) {
        uint8_t buf[600];
        struct sockaddr_in client;
        socklen_t clen = sizeof(client);

        ssize_t n = recvfrom(cfg->sockfd, buf, sizeof(buf), 0, (struct sockaddr*)&client, &clen);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return -1;
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(buf, (size_t)n, &pv) < 0) {
            send_error(cfg->sockfd, &client, TFTP_ERR_ILLEGAL_OP, "Illegal TFTP operation");
            continue;
        }

        if (!tftp_mode_is_supported(pv.mode)) {
            send_error(cfg->sockfd, &client, TFTP_ERR_ILLEGAL_OP, "Only octet mode supported");
            continue;
        }

        if (!tftp_filename_is_safe(pv.filename)) {
            send_error(cfg->sockfd, &client, TFTP_ERR_ACCESS_VIOLATION, "Unsafe filename");
            continue;
        }

        bool want_bigfile = false;
        const char *bf = tftp_get_option_value(&pv, "bigfile");
        if(bf && strcmp(bf, "1") == 0) want_bigfile = true;

        bool want_windowsize = false;
        int windowsize_value = 1;

        const char *ws = tftp_get_option_value(&pv, "windowsize");
        if (ws && *ws) {
            int v = atoi(ws);
            windowsize_value = clamp_windowsize_s(v);
            want_windowsize = true;
        }
        
        int sess = net_udp_socket();
        if (sess < 0) {
            perror("socket(session)");
            continue;
        }

        if (net_set_recv_timeout_ms(sess, cfg->timeout_ms) < 0) {
            perror("setsockopt(session)");
            close(sess);
            continue;
        }

        struct sockaddr_in any = {0};
        any.sin_family = AF_INET;
        any.sin_addr.s_addr = htonl(INADDR_ANY);
        any.sin_port = htons(0);

        if (bind(sess, (struct sockaddr*)&any, sizeof(any)) < 0) {
            perror("bind(session)");
            close(sess);
            continue;
        }

        tftp_client_thread_args_t *thread_args = malloc(sizeof(tftp_client_thread_args_t));
        if (!thread_args) {
            perror("malloc(thread_args)");
            close(sess);
            continue;
        }
        
        thread_args->sess_sock = sess;
        thread_args->client_addr = client;
        thread_args->client_len = clen;
        thread_args->request = pv;
        thread_args->cfg = cfg;
        thread_args->want_bigfile = want_bigfile;
        thread_args->want_windowsize = want_windowsize;
        thread_args->windowsize_value = windowsize_value;
        
        pthread_t tid;
        if (pthread_create(&tid, NULL, handle_client_thread, (void*)thread_args) != 0) {
            perror("pthread_create");
            close(sess);
            free(thread_args);
            continue;
        }
        
        pthread_detach(tid);
    }

    return 0;
}