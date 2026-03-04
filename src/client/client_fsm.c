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

// Inclure le fichier d'en-tête pour les définitions du protocole TFTP.
#include "tftp.h"
// Inclure le fichier d'en-tête pour les fonctions réseau personnalisées.
#include "net.h"

/* ---------- ---------- ---------- */
#include <stdbool.h>
/* ---------- ---------- ---------- */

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
    ssize_t s = sendto(sock, buf, len, 0, (const struct sockaddr*)dst, sizeof(*dst));
    // Retourne 0 si tous les octets ont été envoyés avec succès, -1 sinon.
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
        // Si l'erreur est un timeout (EWOULDBLOCK ou EAGAIN), retourne 0.
        if (errno == EWOULDBLOCK || errno == EAGAIN) return 0;
        // Pour toute autre erreur, retourne -1.
        return -1;
    }
    // Retourne le nombre d'octets reçus.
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

/* ---------- ---------- ---------- */

/* -------------------- Fonction GET (RRQ - Read Request) -------------------- */
int tftp_client_get(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *remote_file,
                    const char *local_file,
                    int want_bigfile)
{
    // Vérifie si les pointeurs de configuration et d'informations sur les fichiers/serveurs sont valides.
    if (!cfg || !server_ip || !remote_file || !local_file) return -1;

    // 1) Préparer l'adresse du serveur d'écoute (port par défaut 69 pour la requête initiale).
    struct sockaddr_in serv_listen;
    // Tente de créer l'adresse IPv4 du serveur.
    if (net_make_ipv4_addr(server_ip, (uint16_t)port, &serv_listen) < 0) {
        // Affiche une erreur si l'adresse du serveur est invalide.
        fprintf(stderr, "Invalid server address\n");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    /* ---------- ---------- ---------- */
    tftp_option_kv_t opts[1]; // Tableau pour les options TFTP.
    memset(opts, 0, sizeof(opts)); // Initialise le tableau d'options à zéro.
    strncpy(opts[0].key, "bigfile", TFTP_MAX_OPT_KEY - 1); // Définit la clé de l'option "bigfile".
    strncpy(opts[0].val, "1", TFTP_MAX_OPT_VAL - 1); // Définit la valeur de l'option "bigfile" à "1" (activée).
    /* ---------- ---------- ---------- */

    // 2) Construire le paquet RRQ (Read Request).
    uint8_t pkt[600]; // Buffer pour le paquet.
    int rrq_len;

    /* ---------- ---------- ---------- */
    if(want_bigfile){
        tftp_option_kv_t opts[1];
        memset(opts, 0, sizeof(opts));
        strncpy(opts[0].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[0].val, "1", TFTP_MAX_OPT_VAL - 1);
        rrq_len = tftp_build_rrq_opts(pkt, sizeof(pkt), remote_file, "octet", opts, 1);
    } else {
        rrq_len = tftp_build_rrq(pkt, sizeof(pkt), remote_file, "octet");
    }
    /* ---------- ---------- ---------- */
    
    if (rrq_len < 0) {
        // Affiche une erreur si la construction du RRQ a échoué.
        fprintf(stderr, "RRQ build failed\n");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    // 3) Ouvrir le fichier local en écriture binaire (O_WRONLY), le créer s'il n'existe pas (O_CREAT),
    // et tronquer son contenu s'il existe (O_TRUNC), avec des permissions 0666.
    int  f = open(local_file, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    // Vérifie si l'ouverture du fichier a échoué.
    if (f < 0) {
        // Affiche une erreur système.
        perror("open");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }
	//Stop and Wait
    // Variables d'état de la Machine à états Finis (FSM).
    struct sockaddr_in serv_tid;     // Adresse du serveur "réel" après la 1ère réponse (avec le port éphémère).
    int tid_known = 0; // Indicateur pour savoir si le TID (Transfer ID) du serveur est connu.

    /* ---------- ---------- ---------- */
    bool bigfile_enabled = false;
    bool oack_seen = false;
    /* ---------- ---------- ---------- */

    uint16_t expected_block = 1; // Le numéro de bloc attendu, commence à 1.
    int retries = 0; // Compteur de tentatives de retransmission.

    // Mémorise le "dernier paquet envoyé" pour d'éventuelles retransmissions (RRQ puis ACK).
    uint8_t last_sent[600]; // Buffer pour stocker le dernier paquet envoyé.
    size_t last_len = (size_t)rrq_len; // Longueur du dernier paquet envoyé.
    // Copie le paquet RRQ dans 'last_sent' car c'est le premier paquet envoyé.
    memcpy(last_sent, pkt, last_len); //ici je sauvgarde le paquet que je vien d'envoyer

    // 4) Envoyer le paquet RRQ (vers le port d'écoute initial du serveur).
    if (send_pkt(cfg->sockfd, &serv_listen, pkt, (size_t)rrq_len) < 0) {
        // Affiche une erreur si l'envoi du RRQ échoue.
        perror("sendto(RRQ)");
        // Ferme le fichier local.
        close(f);
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    // 5) Boucle principale pour la réception des paquets DATA ou ERROR.
    while (1) {
        // Structure pour stocker l'adresse de l'expéditeur du paquet.
        struct sockaddr_in from;
        // Buffer de réception, taille maximale DATA (4 octets d'en-tête + 512 octets de données).
        uint8_t rbuf[600];
        // Reçoit un paquet.
        int n = recv_pkt(cfg->sockfd, rbuf, sizeof(rbuf), &from);

        // Vérifie si une erreur irrécupérable est survenue lors de la réception.
        if (n < 0) {
            // Affiche une erreur système.
            perror("recvfrom");
            // Ferme le fichier local.
            close(f);
            // Retourne -1 pour indiquer un échec.
            return -1;
        }

        // Timeout (n == 0) -> retransmission du dernier paquet.
        if (n == 0) {
            // Incrémente le compteur de tentatives.
            retries++;
            // Vérifie si le nombre maximal de tentatives est dépassé.
            if (retries > cfg->max_retries) {
                // Affiche un message d'erreur de timeout.
                fprintf(stderr, "Timeout: too many retries\n");
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }
            // Retransmet le dernier paquet envoyé, soit vers serv_tid (si connu), soit vers serv_listen.
            (void)send_pkt(cfg->sockfd, tid_known ? &serv_tid : &serv_listen, last_sent, last_len);
            // Continue la boucle pour attendre une nouvelle réponse.
            continue;
        }

        // Gestion de la première réponse: fixer le TID du serveur (port éphémère).
        if (!tid_known) {
		// Vérifie si l'adresse IP de l'expéditeur correspond à celle du serveur initial.
		if (from.sin_addr.s_addr != serv_listen.sin_addr.s_addr) {
			// Affiche un avertissement si le paquet vient d'une IP inconnue.
			printf("Attention : Paquet reçu d'une IP inconnue. Ignoré.\n");
			// Ignore le paquet et attend le vrai serveur.
			continue; // On n'enregistre PAS le TID, on attend le vrai serveur
 		}
	    	// Si l'IP est correcte, accepte le nouveau TID (Transfer ID).
		serv_tid = from;
		// Marque que le TID est maintenant connu.
		tid_known = 1;
        } else {
            // Si le TID est déjà connu, vérifie que le paquet provient du même pair (même IP et même port éphémère).
            if (!same_peer(&from, &serv_tid)) {
                // Buffer pour un paquet d'erreur.
                uint8_t epkt[200];//error packet
                // Construit un paquet d'erreur pour "Unknown transfer ID".
                int elen = tftp_build_error(epkt, sizeof(epkt), TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
                // Si le paquet d'erreur est construit avec succès, l'envoie à l'expéditeur inconnu.
                if (elen > 0) (void)send_pkt(cfg->sockfd, &from, epkt, (size_t)elen);
                // Ignore le paquet.
                continue;
            }
        }

        // Parser le paquet reçu.
        tftp_packet_view_t pv;//un packet avec tous les champs	
        // Tente de parser le paquet reçu.
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) {
            // Si le paquet est invalide, on l'ignore (ou on envoie un ERROR d'opération illégale).
            continue;
        }

        // Si le paquet reçu est un paquet d'erreur.
        if (pv.opcode == TFTP_OP_ERROR) {
            // Affiche l'erreur TFTP.
            fprintf(stderr, "TFTP ERROR %u: %s\n", (unsigned)pv.errcode, pv.errmsg);
            // Ferme le fichier local.
            close(f);
            // Retourne -1 pour indiquer un échec.
            return -1;
        }

        /* ---------- ---------- ---------- */
        if(pv.opcode == TFTP_OP_OACK){
            const char *v = tftp_get_option_value(&pv, "bigfile");
            if(v && strcmp(v, "1") == 0){
                bigfile_enabled = true;
            }
            oack_seen = true;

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

            expected_block = 1; // après OACK, on attend le bloc 1 (pas de bloc 0 dans les DATA)
            continue; // on attend le prochain paquet (DATA ou OACK)
        }
        /* ---------- ---------- ---------- */

        // En mode GET, on attend uniquement des paquets DATA.
        if (pv.opcode != TFTP_OP_DATA) {
            // Si ce n'est pas un paquet DATA, on l'ignore.
            continue;
        }

        // Si le serveur ignore les options, on peut détecter que le premier paquet DATA est en fait le bloc 1 (et pas un bloc 0 optionnel).
        (void)oack_seen; // pour éviter un warning si on n'utilise pas oack_seen dans cette version

        // Gestion des blocs de données.
        // Si le numéro de bloc du paquet reçu correspond au bloc attendu.
        if (pv.block == expected_block) {
            // écrire data
            if (pv.data_len > 0) {
                // écrit les données dans le fichier.
                ssize_t w = write(f, pv.data, pv.data_len);
                // Vérifie si l'écriture a échoué ou n'a pas écrit tous les octets.
                if (w < 0 || (size_t)w != pv.data_len) {//si un problème à empêché le write
                    // Affiche une erreur système.
                    perror("write");
                    // Ferme le fichier local.
                    close(f);
                    // Retourne -1 pour indiquer un échec.
                    return -1;
                }
            }

            // envoyer ACK
            uint8_t ack[4]; // Buffer pour le paquet ACK.
            // Construit le paquet ACK pour le bloc reçu.
            int ack_len = tftp_build_ack(ack, sizeof(ack), pv.block);
            // Vérifie si la construction de l'ACK a échoué.
            if (ack_len < 0) {
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }
            // Envoie le paquet ACK au serveur.
            if (send_pkt(cfg->sockfd, &serv_tid, ack, (size_t)ack_len) < 0) {
                // Affiche une erreur si l'envoi de l'ACK échoue.
                perror("sendto(ACK)");
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }

            // Le dernier paquet envoyé devient l'ACK (pour les retransmissions éventuelles).
            memcpy(last_sent, ack, (size_t)ack_len);
            // Met à jour la longueur du dernier paquet envoyé.
            last_len = (size_t)ack_len;

            // Rinitialise le compteur de tentatives.
            retries = 0;
            
            /* ---------- ---------- ---------- */
            expected_block = next_block(expected_block, bigfile_enabled);
            /* ---------- ---------- ---------- */

            // fin: dernier DATA < 512
            if (pv.data_len < TFTP_BLOCK_SIZE) {
                // Ferme le fichier local.
                close(f);
                // Retourne 0 pour indiquer un succès.
                return 0; // succès
            }
        }
        // Si le paquet DATA reçu est un doublon du bloc précédent (serveur n'a pas vu notre ACK).
        else {
            uint16_t prev = prev_expected(expected_block, bigfile_enabled);
            if (pv.block == prev) {
                // Construit l'ACK pour le bloc précédent.
                uint8_t ack[4];
                int ack_len = tftp_build_ack(ack, sizeof(ack), pv.block);
                // Si l'ACK est construit avec succès, l'envoie au serveur.
                if (ack_len > 0) (void)send_pkt(cfg->sockfd, &serv_tid, ack, (size_t)ack_len);
            }
        }
    }
}

/* -------------------- Fonction PUT (WRQ - Write Request) -------------------- */
int tftp_client_put(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *local_file,
                    const char *remote_file,
                    int want_bigfile)
{
    if (!cfg || !server_ip || !local_file || !remote_file) return -1;

    struct sockaddr_in serv_listen;
    if (net_make_ipv4_addr(server_ip, (uint16_t)port, &serv_listen) < 0) {
        fprintf(stderr, "Invalid server address\n");
        return -1;
    }

    /* ---------- ---------- ---------- */
    uint8_t pkt[600];
    int wrq_len;

    if(want_bigfile){
        tftp_option_kv_t opts[1];
        memset(opts, 0, sizeof(opts));
        strncpy(opts[0].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(opts[0].val, "1", TFTP_MAX_OPT_VAL - 1);
        wrq_len = tftp_build_wrq_opts(pkt, sizeof(pkt), remote_file, "octet", opts, 1);
    } else {
        wrq_len = tftp_build_wrq(pkt, sizeof(pkt), remote_file, "octet");
    }

    /* ---------- ---------- ---------- */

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

    uint8_t last_sent[4 + TFTP_BLOCK_SIZE];
    size_t last_len = (size_t)wrq_len;
    memcpy(last_sent, pkt, last_len);

    if (send_pkt(cfg->sockfd, &serv_listen, pkt, (size_t)wrq_len) < 0) {
        perror("sendto(WRQ)");
        close(f);
        return -1;
    }

    /* ACK attendu (au début, ACK(0) ou OACK) */
    uint16_t expected_ack = 0;

    /* prochain bloc DATA à envoyer */
    uint16_t next_to_send = 1;

    bool last_data_sent = false;
    uint16_t last_data_block = 0;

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

            /* OACK se traite comme "validation initiale" -> on peut envoyer DATA(1) */
            expected_ack = 0;
        }
        else if (pv.opcode == TFTP_OP_ACK) {
            /* On accepte uniquement l'ACK attendu */
            if (pv.block != expected_ack) {
                /* si ACK dupliqué, on ignore */
                continue;
            }

            /* Si c'était l'ACK du dernier bloc -> fin */
            if (last_data_sent && pv.block == last_data_block) {
                close(f);
                return 0;
            }
        }
        else {
            continue;
        }

        /* Envoyer le prochain DATA */
        uint8_t data_buf[TFTP_BLOCK_SIZE];
        ssize_t rd = read(f, data_buf, TFTP_BLOCK_SIZE);
        if (rd < 0) {
            perror("read");
            close(f);
            return -1;
        }

        uint8_t dpkt[4 + TFTP_BLOCK_SIZE];
        int dlen = tftp_build_data(dpkt, sizeof(dpkt), next_to_send, data_buf, (size_t)rd);
        if (dlen < 0) {
            close(f);
            return -1;
        }

        if (send_pkt(cfg->sockfd, &serv_tid, dpkt, (size_t)dlen) < 0) {
            perror("sendto(DATA)");
            close(f);
            return -1;
        }

        memcpy(last_sent, dpkt, (size_t)dlen);
        last_len = (size_t)dlen;
        retries = 0;

        expected_ack = next_to_send;
        last_data_block = next_to_send;

        if ((size_t)rd < TFTP_BLOCK_SIZE) {
            last_data_sent = true;
        }

        next_to_send = next_block(next_to_send, bigfile_enabled);
    }
}