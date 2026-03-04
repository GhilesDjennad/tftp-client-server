#define _XOPEN_SOURCE 600

// Inclure la bibliothèque d'entrée/sortie standard pour les fonctions comme printf.
#include <stdio.h>
// Inclure la bibliothèque de manipulation de chaînes de caractères pour les fonctions comme strcmp.
#include <string.h>
// Inclure la bibliothèque des numéros d'erreur système (errno).
#include <errno.h>
// Inclure la bibliothèque pour les fonctions Unix standard comme close.
#include <unistd.h>
// Inclure la bibliothèque pour la manipulation des descripteurs de fichiers (open, fcntl).
#include <fcntl.h>

// Inclure la bibliothèque pour les fonctions de gestion des sockets.
#include <sys/socket.h>
// Inclure la bibliothèque pour les structures d'adresses Internet (IPv4, IPv6).
#include <netinet/in.h>
#include <stdlib.h>
#include <arpa/inet.h>

// Inclure le fichier d'en-tête pour les définitions du protocole TFTP.
#include "tftp.h"
// Inclure le fichier d'en-tête pour les fonctions réseau personnalisées.
#include "net.h"

/* ---------- ---------- ---------- */
#include <stdbool.h>
/* ---------- ---------- ---------- */

/* ===================== WINDOWS / PIPELINE HELPERS (PUT) ===================== */

#ifndef TFTP_MAX_WINDOW
#define TFTP_MAX_WINDOW 64
#endif

static int send_pkt(int sock, const struct sockaddr_in *dst, const uint8_t *buf, size_t len);
static uint16_t next_block(uint16_t cur, bool bigfile_enabled);
static int clamp_windowsize(int w);

typedef struct {
    uint16_t block;
    size_t   len;
    uint8_t  pkt[4 + TFTP_BLOCK_SIZE];
    int      eof;   /* 1 si ce bloc est le dernier (data_len < 512) */
    int      used;  /* 1 si slot occupée */
} win_slot_t;

/* Retourne 1 si b est dans la plage [base .. prev(next_send)] */
static int block_in_range(uint16_t base, uint16_t next_send, uint16_t b, bool bigfile_enabled)
{
    uint16_t cur = base;
    while (cur != next_send) {
        if (cur == b) return 1;
        cur = next_block(cur, bigfile_enabled);
    }
    return 0;
}

/* Compte combien de blocs sont en vol entre base et next_send */
static int inflight_count(uint16_t base, uint16_t next_send, bool bigfile_enabled)
{
    int c = 0;
    uint16_t cur = base;
    while (cur != next_send) {
        c++;
        cur = next_block(cur, bigfile_enabled);
        if (c > 100000) break; /* sécurité */
    }
    return c;
}

/* Stocke un paquet dans une slot libre */
static int win_store(win_slot_t *win, int win_cap,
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

/* Libère les slots entre base et ack inclus (en suivant l’ordre des blocs) */
static void win_clear_acked(win_slot_t *win, int win_cap,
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

/* Ré-envoie tous les paquets stockés de base à next_send-1 */
static void win_resend_from_base(const tftp_client_cfg_t *cfg,
                                 const struct sockaddr_in *serv_tid,
                                 win_slot_t *win, int win_cap,
                                 uint16_t base, uint16_t next_send,
                                 bool bigfile_enabled)
{
    uint16_t cur = base;
    while (cur != next_send) {
        for (int i = 0; i < win_cap; i++) {
            if (win[i].used && win[i].block == cur) {
                (void)send_pkt(cfg->sockfd, serv_tid, win[i].pkt, win[i].len);
                break;
            }
        }
        cur = next_block(cur, bigfile_enabled);
    }
}

/* ===================== END HELPERS ===================== */

// Fonction statique pour vérifier si deux adresses de pair sont identiques.
static int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    // Compare la famille d'adresses, le port et l'adresse IP.
    return a->sin_family == b->sin_family &&
           a->sin_port == b->sin_port &&
           a->sin_addr.s_addr == b->sin_addr.s_addr;
}

/* Fonction statique pour envoyer un paquet (buf, len) vers une destination (dst). */
static int send_pkt(int sock, const struct sockaddr_in *dst, const uint8_t *buf, size_t len)
{
    // Envoie des données via le socket spécifié vers l'adresse de destination.
    /* Debug: log send details */
    fprintf(stderr, "DEBUG: send_pkt sock=%d len=%zu to %s:%d\n", sock, len,
            inet_ntoa(dst->sin_addr), ntohs(dst->sin_port));
    ssize_t s = sendto(sock, buf, len, 0, (const struct sockaddr*)dst, sizeof(*dst));
    if (s < 0) perror("sendto");
    /* Retourne 0 si tous les octets ont été envoyés avec succès, -1 sinon. */
    return (s == (ssize_t)len) ? 0 : -1;
}

/* Fonction statique pour recevoir un paquet dans buf. Remplit from + fromlen.
   Retourne: nb octets reçus, 0 si rien (timeout), -1 si erreur */
static int recv_pkt(int sock, uint8_t *buf, size_t cap, struct sockaddr_in *from)
{
    // Définit la taille de la structure d'adresse pour recvfrom.
    socklen_t fromlen = sizeof(*from);
    // Reçoit des données via le socket spécifié et stocke l'adresse de l'expéditeur.
    ssize_t r = recvfrom(sock, buf, cap, 0, (struct sockaddr*)from, &fromlen);
    // Vérifie si une erreur est survenue lors de la réception.
    if (r < 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) {
            fprintf(stderr, "DEBUG: recv_pkt timeout on sock=%d\n", sock);
            return 0;
        }
        perror("recvfrom");
        return -1;
    }
    /* Debug: log received packet */
    fprintf(stderr, "DEBUG: recv_pkt sock=%d len=%zd from %s:%d\n", sock, r,
            inet_ntoa(from->sin_addr), ntohs(from->sin_port));
    return (int)r;
}

/* ---------- ---------- ---------- */
static uint16_t next_block(uint16_t cur, bool bigfile_enabled){
    return bigfile_enabled ? tftp_bigfile_next(cur) : tftp_std_next(cur);
}

static uint16_t prev_expected(uint16_t expected, bool bigfile_enabled){
    if(!bigfile_enabled){
        return (uint16_t)(expected - 1);
    }
    return tftp_bigfile_prev_expected(expected);
}

static int clamp_windowsize(int w){
    if(w < 1) return 1;
    if(w > 64) return 64;
    return w;
}

static int is_block_in_range(uint16_t base, uint16_t next, uint16_t b, bool bigfile_enabled){
    /* Vérifie si b est dans [base .. prev(next)] en itérant */
    uint16_t cur = base;
    while (cur != next){
        if(cur == b) return 1;
        cur = next_block(cur, bigfile_enabled);
    }
    return 0;
}

/* ---------- ---------- ---------- */

/* -------------------- Fonction GET (RRQ - Read Request) -------------------- */
int tftp_client_get(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *remote_file,
                    const char *local_file,
                    int want_bigfile,
                    int want_windowsize,
                    int windowsize_value)
{
    if (!cfg || !server_ip || !remote_file || !local_file) return -1;

    /* Debug: affichage des paramètres d'appel */
    fprintf(stderr, "DEBUG: tftp_client_get(server=%s port=%d remote=%s local=%s want_bigfile=%d want_windowsize=%d windowsize_value=%d)\n",
            server_ip, port, remote_file, local_file, want_bigfile, want_windowsize, windowsize_value);

    struct sockaddr_in serv_listen;
    if (net_make_ipv4_addr(server_ip, (uint16_t)port, &serv_listen) < 0) {
        fprintf(stderr, "Invalid server address\n");
        return -1;
    }

    /* ---------- Build RRQ (with optional options) ---------- */
    uint8_t pkt[600];
    int rrq_len;

    tftp_option_kv_t opts[2];
    size_t nopts = 0;
    memset(opts, 0, sizeof(opts));

    if (want_bigfile) {
        strncpy(opts[nopts].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[nopts].val, "1", TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    if (want_windowsize) {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%d", clamp_windowsize(windowsize_value));
        strncpy(opts[nopts].key, "windowsize", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[nopts].val, tmp, TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    if (nopts > 0) {
        rrq_len = tftp_build_rrq_opts(pkt, sizeof(pkt), remote_file, "octet", opts, nopts);
    } else {
        rrq_len = tftp_build_rrq(pkt, sizeof(pkt), remote_file, "octet");
    }

    if (rrq_len < 0) {
        fprintf(stderr, "RRQ build failed\n");
        return -1;
    }

    int f = open(local_file, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (f < 0) {
        perror("open");
        return -1;
    }

    struct sockaddr_in serv_tid;
    int tid_known = 0;

    bool bigfile_enabled = false;
    bool oack_seen = false;

    /* windowsize effectif (négocié). Par défaut: 1 */
    int window = want_windowsize ? clamp_windowsize(windowsize_value) : 1;

    uint16_t expected_block = 1; /* prochain bloc attendu (en ordre) */
    int retries = 0;

    uint8_t last_sent[600];
    size_t last_len = (size_t)rrq_len;
    memcpy(last_sent, pkt, last_len);

    if (send_pkt(cfg->sockfd, &serv_listen, pkt, (size_t)rrq_len) < 0) {
        perror("sendto(RRQ)");
        close(f);
        return -1;
    }

    /* Pour ACK cumulatif */
    int in_order_since_ack = 0;
    uint16_t last_in_order = 0; /* dernier bloc reçu en ordre */

    while (1) {
        struct sockaddr_in from;
        uint8_t rbuf[600];
        int n = recv_pkt(cfg->sockfd, rbuf, sizeof(rbuf), &from);

        if (n < 0) {
            perror("recvfrom");
            close(f);
            return -1;
        }

        if (n == 0) {
            retries++;
            if (retries > cfg->max_retries) {
                fprintf(stderr, "Timeout: too many retries\n");
                close(f);
                return -1;
            }
            (void)send_pkt(cfg->sockfd, tid_known ? &serv_tid : &serv_listen, last_sent, last_len);
            continue;
        }

        if (!tid_known) {
            if (from.sin_addr.s_addr != serv_listen.sin_addr.s_addr) {
                printf("Attention : Paquet reçu d'une IP inconnue. Ignoré.\n");
                continue;
            }
            serv_tid = from;
            tid_known = 1;
        } else {
            if (!same_peer(&from, &serv_tid)) {
                uint8_t epkt[200];
                int elen = tftp_build_error(epkt, sizeof(epkt), TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
                if (elen > 0) (void)send_pkt(cfg->sockfd, &from, epkt, (size_t)elen);
                continue;
            }
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;

        if (pv.opcode == TFTP_OP_ERROR) {
            fprintf(stderr, "TFTP ERROR %u: %s\n", (unsigned)pv.errcode, pv.errmsg);
            close(f);
            return -1;
        }

        /* -------- OACK (options) -------- */
        if (pv.opcode == TFTP_OP_OACK) {
            const char *v = tftp_get_option_value(&pv, "bigfile");
            if (v && strcmp(v, "1") == 0) bigfile_enabled = true;

            const char *ws = tftp_get_option_value(&pv, "windowsize");
            if (ws) window = clamp_windowsize(atoi(ws));

            /* Debug: options reçues dans OACK */
            fprintf(stderr, "DEBUG: OACK received: bigfile=%d windowsize=%d (negotiated)\n", bigfile_enabled, window);

            oack_seen = true;

            /* ACK(0) obligatoire après OACK */
            uint8_t ack0[4];
            int ack_len = tftp_build_ack(ack0, sizeof(ack0), 0);
            if (ack_len < 0) {
                close(f);
                return -1;
            }
            if (send_pkt(cfg->sockfd, &serv_tid, ack0, (size_t)ack_len) < 0) {
                perror("sendto(ACK0)");
                close(f);
                return -1;
            }

            memcpy(last_sent, ack0, (size_t)ack_len);
            last_len = (size_t)ack_len;
            retries = 0;

            expected_block = 1;
            in_order_since_ack = 0;
            last_in_order = 0;

            continue;
        }

        /* GET : on attend DATA uniquement (après OACK éventuel) */
        if (pv.opcode != TFTP_OP_DATA) {
            continue;
        }

        (void)oack_seen;

        /* -------- Go-Back-N côté réception --------
           - on n'accepte que le bloc attendu
           - si bloc dupliqué (bloc précédent), on renvoie l'ACK cumulatif
           - si bloc en avance (out-of-order), on ignore
        */
        if (pv.block == expected_block) {

            if (pv.data_len > 0) {
                ssize_t w = write(f, pv.data, pv.data_len);
                if (w < 0 || (size_t)w != pv.data_len) {
                    perror("write");
                    close(f);
                    return -1;
                }
            }

            last_in_order = expected_block;
            expected_block = next_block(expected_block, bigfile_enabled);
            in_order_since_ack++;

            /* condition d'envoi ACK cumulatif :
               - fenêtre pleine
               - ou fin de transfert (dernier DATA < 512)
            */
            if (in_order_since_ack >= window || pv.data_len < TFTP_BLOCK_SIZE) {
                uint8_t ack[4];
                int ack_len = tftp_build_ack(ack, sizeof(ack), last_in_order);
                if (ack_len < 0) {
                    close(f);
                    return -1;
                }
                if (send_pkt(cfg->sockfd, &serv_tid, ack, (size_t)ack_len) < 0) {
                    perror("sendto(ACK)");
                    close(f);
                    return -1;
                }

                memcpy(last_sent, ack, (size_t)ack_len);
                last_len = (size_t)ack_len;
                retries = 0;

                in_order_since_ack = 0;
            }

            /* fin: dernier DATA < 512 */
            if (pv.data_len < TFTP_BLOCK_SIZE) {
                close(f);
                return 0;
            }

        } else {
            /* si le serveur renvoie un doublon du bloc précédent */
            uint16_t prev = prev_expected(expected_block, bigfile_enabled);
            if (pv.block == prev) {
                /* renvoyer ACK cumulatif (prev) */
                uint8_t ack[4];
                int ack_len = tftp_build_ack(ack, sizeof(ack), pv.block);
                if (ack_len > 0) {
                    (void)send_pkt(cfg->sockfd, &serv_tid, ack, (size_t)ack_len);
                    memcpy(last_sent, ack, (size_t)ack_len);
                    last_len = (size_t)ack_len;
                }
            }
            /* sinon : out-of-order en avance -> ignore (Go-Back-N simple) */
        }
    }
}

/* -------------------- Fonction PUT (WRQ - Write Request) -------------------- */
int tftp_client_put(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *local_file,
                    const char *remote_file,
                    int want_bigfile,
                    int want_windowsize,
                    int windowsize_value)
{
    if (!cfg || !server_ip || !local_file || !remote_file) return -1;

    /* Debug: affichage des paramètres d'appel */
    fprintf(stderr, "DEBUG: tftp_client_put(server=%s port=%d local=%s remote=%s want_bigfile=%d want_windowsize=%d windowsize_value=%d)\n",
            server_ip, port, local_file, remote_file, want_bigfile, want_windowsize, windowsize_value);

    struct sockaddr_in serv_listen;
    if (net_make_ipv4_addr(server_ip, (uint16_t)port, &serv_listen) < 0) {
        fprintf(stderr, "Invalid server address\n");
        return -1;
    }

    /* ---------- Build WRQ (with optional options) ---------- */
    uint8_t pkt[600];
    int wrq_len;

    tftp_option_kv_t opts[2];
    size_t nopts = 0;
    memset(opts, 0, sizeof(opts));

    if (want_bigfile) {
        strncpy(opts[nopts].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[nopts].val, "1", TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    if (want_windowsize) {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%d", clamp_windowsize(windowsize_value));
        strncpy(opts[nopts].key, "windowsize", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[nopts].val, tmp, TFTP_MAX_OPT_VAL - 1);
        nopts++;
    }

    if (nopts > 0) {
        wrq_len = tftp_build_wrq_opts(pkt, sizeof(pkt), remote_file, "octet", opts, nopts);
    } else {
        wrq_len = tftp_build_wrq(pkt, sizeof(pkt), remote_file, "octet");
    }

    if (wrq_len < 0) {
        fprintf(stderr, "WRQ build failed\n");
        return -1;
    }

    int f = open(local_file, O_RDONLY);
    if (f < 0) {
        perror("open");
        return -1;
    }

    struct sockaddr_in serv_tid;
    int tid_known = 0;

    bool bigfile_enabled = false;

    int retries = 0;

    /* last_sent sert encore pour retransmettre le WRQ tant que le TID n'est pas connu */
    uint8_t last_sent[4 + TFTP_BLOCK_SIZE];
    size_t last_len = (size_t)wrq_len;
    memcpy(last_sent, pkt, last_len);

    if (send_pkt(cfg->sockfd, &serv_listen, pkt, (size_t)wrq_len) < 0) {
        perror("sendto(WRQ)");
        close(f);
        return -1;
    }

    /* ---------- Pipeline state ---------- */
    int window = want_windowsize ? clamp_windowsize(windowsize_value) : 1;

    win_slot_t win[TFTP_MAX_WINDOW];
    memset(win, 0, sizeof(win));

    uint16_t base = 1;        /* premier bloc non acquitté */
    uint16_t next_send = 1;   /* prochain bloc à envoyer */

    int eof_sent = 0;
    uint16_t eof_block = 0;

    while (1) {
        struct sockaddr_in from;
        uint8_t rbuf[600];
        int n = recv_pkt(cfg->sockfd, rbuf, sizeof(rbuf), &from);

        if (n < 0) {
            perror("recvfrom");
            close(f);
            return -1;
        }

        if (n == 0) {
            retries++;
            if (retries > cfg->max_retries) {
                fprintf(stderr, "Timeout: too many retries\n");
                close(f);
                return -1;
            }

            if (!tid_known) {
                /* pas encore de TID -> retransmettre le WRQ */
                (void)send_pkt(cfg->sockfd, &serv_listen, last_sent, last_len);
            } else {
                /* Go-Back-N : retransmettre la fenêtre en vol */
                win_resend_from_base(cfg, &serv_tid, win, TFTP_MAX_WINDOW, base, next_send, bigfile_enabled);
            }
            continue;
        }

        if (!tid_known) {
            if (from.sin_addr.s_addr != serv_listen.sin_addr.s_addr) {
                continue;
            }
            serv_tid = from;
            tid_known = 1;
        } else {
            if (!same_peer(&from, &serv_tid)) {
                uint8_t epkt[200];
                int elen = tftp_build_error(epkt, sizeof(epkt), TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
                if (elen > 0) (void)send_pkt(cfg->sockfd, &from, epkt, (size_t)elen);
                continue;
            }
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;

        if (pv.opcode == TFTP_OP_ERROR) {
            fprintf(stderr, "TFTP ERROR %u: %s\n", (unsigned)pv.errcode, pv.errmsg);
            close(f);
            return -1;
        }

        /* Début de transfert : serveur peut répondre OACK ou ACK(0) */
        if (pv.opcode == TFTP_OP_OACK) {
            const char *v = tftp_get_option_value(&pv, "bigfile");
            if (v && strcmp(v, "1") == 0) bigfile_enabled = true;

            const char *ws = tftp_get_option_value(&pv, "windowsize");
            if (ws) window = clamp_windowsize(atoi(ws));

            retries = 0;
        }
        else if (pv.opcode == TFTP_OP_ACK) {

            if (pv.block == 0) {
                /* ACK(0) = validation WRQ standard */
                retries = 0;
            } else {
                /* accepter uniquement les ACK dans la fenêtre */
                if (!block_in_range(base, next_send, pv.block, bigfile_enabled)) {
                    continue;
                }

                /* libérer <= ACK et avancer base */
                win_clear_acked(win, TFTP_MAX_WINDOW, base, pv.block, bigfile_enabled);
                base = next_block(pv.block, bigfile_enabled);
                retries = 0;

                /* fin si ACK du dernier bloc */
                if (eof_sent && pv.block == eof_block) {
                    close(f);
                    return 0;
                }
            }
        }
        else {
            continue;
        }

        /* ============ Remplir la fenêtre (pipeline) ============ */
        while (!eof_sent) {
            int inflight = inflight_count(base, next_send, bigfile_enabled);
            if (inflight >= window) break;

            uint8_t data_buf[TFTP_BLOCK_SIZE];
            ssize_t rd = read(f, data_buf, TFTP_BLOCK_SIZE);
            if (rd < 0) {
                perror("read");
                close(f);
                return -1;
            }

            uint8_t dpkt[4 + TFTP_BLOCK_SIZE];
            int dlen = tftp_build_data(dpkt, sizeof(dpkt), next_send, data_buf, (size_t)rd);
            if (dlen < 0) {
                close(f);
                return -1;
            }

            if (send_pkt(cfg->sockfd, &serv_tid, dpkt, (size_t)dlen) < 0) {
                perror("sendto(DATA)");
                close(f);
                return -1;
            }

            if (win_store(win, TFTP_MAX_WINDOW, next_send, dpkt, (size_t)dlen,
                          ((size_t)rd < TFTP_BLOCK_SIZE)) < 0) {
                fprintf(stderr, "Internal error: window buffer full\n");
                close(f);
                return -1;
            }

            if ((size_t)rd < TFTP_BLOCK_SIZE) {
                eof_sent = 1;
                eof_block = next_send;
            }

            next_send = next_block(next_send, bigfile_enabled);
        }
        /* ======================================================= */
    }
}