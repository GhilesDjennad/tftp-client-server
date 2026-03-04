#define _XOPEN_SOURCE 600

#include <stdio.h> // Inclut la bibliothèque standard pour les entrées/sorties (gestion de fichiers, printf).
#include <string.h> // Inclut la bibliothèque pour la manipulation des chaînes de caractères (strlen, memcpy).
#include <errno.h> // Inclut la bibliothèque pour la gestion des numéros d'erreur système (errno).
#include <unistd.h> // Inclut la bibliothèque pour les appels système de type UNIX (close).
#include <stdlib.h> // Inclut la bibliothèque standard pour diverses fonctions utilitaires (atoi, exit).

#include <sys/socket.h> // Inclut les définitions nécessaires pour la programmation de sockets.
#include <netinet/in.h> // Inclut les définitions pour les protocoles Internet (structures sockaddr_in).
#include <arpa/inet.h> // Inclut les définitions pour les opérations sur les adresses IP (inet_ntoa).

#include "tftp.h" // Inclut les définitions spécifiques au protocole TFTP (opcodes, structures).
#include "net.h" // Inclut les fonctions utilitaires réseau personnalisées.

/* Variables globales pour la liste chaînée des rwlocks par fichier */
static tftp_file_lock_entry_t *file_locks_head = NULL;  /* Tête de la liste */
static pthread_mutex_t file_locks_mutex = PTHREAD_MUTEX_INITIALIZER; /* Mutex pour protéger la liste */

/* Fonction pour obtenir ou créer un rwlock pour un fichier donné */
pthread_rwlock_t* tftp_get_file_lock(const char *filename)
{
    pthread_mutex_lock(&file_locks_mutex);

    /* Parcourir la liste pour voir si ce fichier a déjà un rwlock */
    tftp_file_lock_entry_t *current = file_locks_head;
    while (current) {
        if (strcmp(current->filename, filename) == 0) {
            /* Trouvé ! Retourner le rwlock existant */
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

/* Helper: libère un rwlock et affiche un message de log indiquant l'opération et le fichier */
static void tftp_release_file_lock(pthread_rwlock_t *lock, const char *filename, const char *op)
{
    if (!lock) return;
    pthread_rwlock_unlock(lock);
    printf("[%s] verrou libéré: fichier '%s' thread %lu\n", op, filename, (unsigned long)pthread_self());
    fflush(stdout);
}

/* -------------------------------------------------------------------------------------------------------- */

// Compare si deux adresses de client (IP et port) sont identiques.
static int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_family == b->sin_family && // Vérifie si la famille d'adresses est la même.
           a->sin_port == b->sin_port && // Vérifie si le port est le même.
           a->sin_addr.s_addr == b->sin_addr.s_addr; // Vérifie si l'adresse IP est la même.
}

// Envoie un paquet de données via une socket UDP.
static int send_pkt(int sock, const struct sockaddr_in *dst, const uint8_t *buf, size_t len)
{
    // Utilise sendto pour envoyer les données 'buf' de longueur 'len' à l'adresse 'dst'.
    ssize_t s = sendto(sock, buf, len, 0, (const struct sockaddr*)dst, sizeof(*dst));
    // Retourne 0 si la taille envoyée correspond à la taille attendue, sinon -1.
    return (s == (ssize_t)len) ? 0 : -1;
}

// Construit et envoie un paquet d'erreur TFTP.
static void send_error(int sock, const struct sockaddr_in *dst, tftp_errcode_t code, const char *msg)
{
    uint8_t epkt[256]; // Définit un buffer pour le paquet d'erreur.
    // Construit le paquet d'erreur dans le buffer 'epkt'.
    int elen = tftp_build_error(epkt, sizeof(epkt), code, msg);
    // Si le paquet a été construit avec succès (longueur > 0), l'envoie.
    if (elen > 0) (void)send_pkt(sock, dst, epkt, (size_t)elen);
}

// Construit le chemin complet d'un fichier en combinant un répertoire racine et un nom de fichier.
static int build_path(char *out, size_t out_len, const char *root, const char *filename)
{
    // commentaire de base
    // évite d'avoir un double slash "//" si le répertoire racine se termine déjà par '/'.
    if (!out || !root || !filename) return -1; // Vérifie que les pointeurs ne sont pas nuls.

    size_t rl = strlen(root); // Calcule la longueur du chemin racine.
    if (rl > 0 && root[rl - 1] == '/') // Si la racine se termine déjà par un '/'.
        return (snprintf(out, out_len, "%s%s", root, filename) < (int)out_len) ? 0 : -1; // Concatène directement.
    else // Sinon, ajoute un '/'.
        return (snprintf(out, out_len, "%s/%s", root, filename) < (int)out_len) ? 0 : -1; // Concatène avec un '/'.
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

static int server_send_oack_and_wait_ack0(const tftp_server_cfg_t *cfg, int sess_sock,
                                         const struct sockaddr_in *client)
{
    (void)cfg;
    tftp_option_kv_t oopts[1];
    memset(oopts, 0, sizeof(oopts));
    strncpy(oopts[0].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
    strncpy(oopts[0].val, "1", TFTP_MAX_OPT_VAL - 1);

    uint8_t oack[256];
    int olen = tftp_build_oack(oack, sizeof(oack), oopts, 1);
    if (olen < 0) return -1;

    uint8_t last_sent[256];
    memcpy(last_sent, oack, (size_t)olen);
    size_t last_len = (size_t)olen;

    int retries = 0;
    if (send_pkt(sess_sock, client, last_sent, last_len) < 0) return -1;

    while (1) {
        uint8_t rbuf[600];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);

        ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0, (struct sockaddr*)&from, &fl);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                retries++;
                if (retries > cfg->max_retries) return -1;
                (void)send_pkt(sess_sock, client, last_sent, last_len);
                continue;
            }
            return -1;
        }

        if (!same_peer(&from, client)) {
            send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
            continue;
        }

        tftp_packet_view_t pv;
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;

        if (pv.opcode == TFTP_OP_ERROR) return -1;

        if (pv.opcode == TFTP_OP_ACK && pv.block == 0) {
            return 0;
        }
        /* ignore other packets */
    }
}
/* ---------- ---------- ---------- */

// Gère une requête de lecture (RRQ) d'un client.
static int serve_rrq(const tftp_server_cfg_t *cfg, int sess_sock, const struct sockaddr_in *client, const char *filename, bool bigfile_enabled)
{
    char path[1024]; // Buffer pour stocker le chemin complet du fichier.
    if (build_path(path, sizeof(path), cfg->root_dir, filename) < 0) { // Construit le chemin.
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Path too long"); // Envoie une erreur si le chemin est trop long.
        return -1; // Retourne une erreur.
    }

    /* ---------- ---------- ---------- ---------- */
    /* Acquérir le verrou en lecture pour ce fichier */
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

    /* ---------- ---------- ---------- ---------- */

    FILE *f = fopen(path, "rb");//ouvre le fichier en mode lecture binaire ("read binary").
    if (!f) { // Si l'ouverture du fichier échoue.

        /* ---------- ---------- ---------- ---------- */
        // Libère le verrou si le fichier ne peut pas être ouvert (qu'il soit introuvable ou qu'il y ait une violation d'accès).
        tftp_release_file_lock(file_lock, filename, "RRQ");
        /* ---------- ---------- ---------- ---------- */

        if(errno == EACCES){ // Si l'erreur est une violation d'accès.
          send_error(sess_sock, client, TFTP_ERR_ACCESS_VIOLATION, "Cannot read file"); // Envoie erreur de violation d'accès.
        } else { // Pour toute autre erreur.
          send_error(sess_sock, client, TFTP_ERR_FILE_NOT_FOUND, "File not found"); // Envoie erreur de fichier non trouvé.
        }
        return -1; // Retourne une erreur.
    }

    /* ---------- ---------- ---------- */
    if (bigfile_enabled){
        if(server_send_oack_and_wait_ack0(cfg, sess_sock, client) < 0){
            fclose(f);
            tftp_release_file_lock(file_lock, filename, "RRQ");
            return -1;
        }
    }
    /*---------- ---------- ---------- */

    uint16_t block = 1; // Initialise le numéro de bloc à 1.
    int retries = 0; // Initialise le compteur de tentatives de retransmission.

    uint8_t last_data[4 + TFTP_BLOCK_SIZE]; // Buffer pour stocker le dernier paquet de données envoyé.
    size_t last_len = 0; // Variable pour stocker la taille du dernier paquet de données.

    while (1) { // Boucle infinie pour envoyer les blocs du fichier.
        // lire un bloc de données depuis le fichier.
        uint8_t data[TFTP_BLOCK_SIZE]; // Buffer pour lire les données du fichier.
        size_t rd = fread(data, 1, TFTP_BLOCK_SIZE, f); // Lit jusqu'à 512 octets du fichier.
        if (ferror(f)) { // Si une erreur de lecture de fichier se produit.
            fclose(f); // Ferme le fichier.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou en cas d'erreur de lecture
            tftp_release_file_lock(file_lock, filename, "RRQ");
            /* ---------- ---------- ---------- ---------- */

            send_error(sess_sock, client, TFTP_ERR_UNDEF, "Read error"); // Envoie une erreur de lecture.
            return -1; // Retourne une erreur.
        }

        // construire le paquet DATA.
        int dlen = tftp_build_data(last_data, sizeof(last_data), block, data, rd); // Construit le paquet DATA.
        if (dlen < 0) { // Si la construction du paquet échoue.
            fclose(f); // Ferme le fichier.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou en cas d'erreur de construction du paquet
            tftp_release_file_lock(file_lock, filename, "RRQ");
            /* ---------- ---------- ---------- ---------- */

            send_error(sess_sock, client, TFTP_ERR_UNDEF, "Build DATA failed"); // Envoie une erreur de construction.
            return -1; // Retourne une erreur.
        }
        last_len = (size_t)dlen; // Met à jour la taille du dernier paquet envoyé.

        // envoyer le paquet DATA.
        if (send_pkt(sess_sock, client, last_data, last_len) < 0) { // Envoie le paquet DATA.
            fclose(f); // Ferme le fichier en cas d'échec de l'envoi.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou en cas d'erreur d'envoi
            tftp_release_file_lock(file_lock, filename, "RRQ");
            /* ---------- ---------- ---------- ---------- */

            return -1; // Retourne une erreur.
        }

        // attendre l'ACK pour le bloc envoyé.
        while (1) { // Boucle pour attendre l'ACK.
            uint8_t rbuf[600]; // Buffer pour recevoir le paquet ACK.
            struct sockaddr_in from; // Structure pour stocker l'adresse de l'expéditeur.
            socklen_t fromlen = sizeof(from); // Taille de la structure d'adresse.

            ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0, (struct sockaddr*)&from, &fromlen); // Reçoit un paquet.
            if (n < 0) { // Si la réception échoue.
                if (errno == EAGAIN || errno == EWOULDBLOCK) { // Si c'est un timeout.
                    retries++; // Incrémente le compteur de tentatives.
                    if (retries > cfg->max_retries) { // Si le nombre maximum de tentatives est dépassé.
                        fclose(f); // Ferme le fichier.

                        /* ---------- ---------- ---------- ---------- */
                        // Libérer le verrou en cas d'erreur de transmission
                        tftp_release_file_lock(file_lock, filename, "RRQ");
                        /* ---------- ---------- ---------- ---------- */

                        return -1; // Abandonne la transmission.
                    }
                    (void)send_pkt(sess_sock, client, last_data, last_len); // Retransmet le dernier paquet DATA.
                    continue; // Recommence la boucle d'attente.
                }
                fclose(f); // Ferme le fichier en cas d'autre erreur.

                /* ---------- ---------- ---------- ---------- */
                // Libérer le verrou en cas d'autre erreur réseau
                tftp_release_file_lock(file_lock, filename, "RRQ");
                /* ---------- ---------- ---------- ---------- */

                return -1; // Retourne une erreur.
            }

            // Si un paquet est reçu d'un autre client (TID inconnu).
            if (!same_peer(&from, client)) {
                send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID"); // Envoie une erreur de TID inconnu.
                continue; // Ignore le paquet et continue d'attendre.
            }

            tftp_packet_view_t pv; // Structure pour l'analyse du paquet.
            if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue; // Analyse le paquet, ignore si invalide.

            if (pv.opcode == TFTP_OP_ERROR) { // Si le client envoie un paquet d'erreur.
                fclose(f); // Ferme le fichier.

                /* ---------- ---------- ---------- ---------- */
                // Libérer le verrou si le client envoie une erreur
                tftp_release_file_lock(file_lock, filename, "RRQ");
                /* ---------- ---------- ---------- ---------- */

                return -1; // Termine la session.
            }

            if (pv.opcode != TFTP_OP_ACK) continue; // Si le paquet n'est pas un ACK, l'ignore.

            if (pv.block == block) { // Si c'est l'ACK pour le bloc attendu.
                retries = 0; // Réinitialise le compteur de tentatives.
                break; // Sort de la boucle d'attente d'ACK et passe au bloc suivant.
            }

            // Si c'est un ACK dupliqué pour un bloc précédent, il est simplement ignoré.
        }

        // Si le dernier bloc lu était plus petit que 512 octets, c'est la fin du fichier.
        if (rd < TFTP_BLOCK_SIZE) {
            fclose(f); // Ferme le fichier.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou une fois le transfert terminé
            tftp_release_file_lock(file_lock, filename, "RRQ");
            /* ---------- ---------- ---------- ---------- */

            return 0; // Le transfert est terminé avec succès.
        }

        /* ---------- ---------- ---------- */
        block = next_block(block, bigfile_enabled); 
        /* ---------- ---------- ---------- */
    }
}

// Gère une requête d'écriture (WRQ) d'un client.
static int serve_wrq(const tftp_server_cfg_t *cfg, int sess_sock, const struct sockaddr_in *client, const char *filename, bool bigfile_enabled)
{
    char path[1024]; // Buffer pour stocker le chemin complet du fichier.
    if (build_path(path, sizeof(path), cfg->root_dir, filename) < 0) { // Construit le chemin.
        send_error(sess_sock, client, TFTP_ERR_UNDEF, "Path too long"); // Envoie une erreur si le chemin est trop long.
        return -1; // Retourne une erreur.
    }

    /* ---------- ---------- ---------- ----------*/
    /* Acquérir le verrou en écriture pour ce fichier */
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

    /* ---------- ---------- ---------- ----------*/

    FILE *f = fopen(path, "wb"); // Ouvre le fichier en mode écriture binaire ("write binary").
    if (!f) { // Si l'ouverture échoue.

        /* ---------- ---------- ---------- ---------- */
        // Libérer le verrou si le fichier ne peut pas être créé ou ouvert pour écriture.
        tftp_release_file_lock(file_lock, filename, "WRQ");
        /* ---------- ---------- ---------- ---------- */

        send_error(sess_sock, client, TFTP_ERR_ACCESS_VIOLATION, "Cannot write file"); // Envoie une erreur de violation d'accès.
        return -1; // Retourne une erreur.
    }

    uint8_t last_resp[256];
    size_t last_resp_len = 0;
    int retries = 0;

    uint16_t expected = 1;

    if(bigfile_enabled){
        // send OACK and then wait DATA(1)
        tftp_option_kv_t oopts[1];
        memset(oopts, 0, sizeof(oopts));
        strncpy(oopts[0].key, "bigfile", TFTP_MAX_OPT_KEY - 1);
        strncpy(oopts[0].val, "1", TFTP_MAX_OPT_VAL - 1);

        int olen = tftp_build_oack(last_resp, sizeof(last_resp), oopts, 1);
        if (olen < 0) {
            fclose(f);
            pthread_rwlock_unlock(file_lock);
            return -1;
        }
        last_resp_len = (size_t)olen;
        (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
    } else {
        // send standard ACK(0)
        int alen = tftp_build_ack(last_resp, sizeof(last_resp), 0); // Construit l'ACK 0.
        if (alen < 0) { // Si la construction de l'ACK échoue.
            fclose(f); // Ferme le fichier.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou une fois le transfert terminé
            tftp_release_file_lock(file_lock, filename, "WRQ");
            /* ---------- ---------- ---------- ---------- */

            return -1; // Retourne une erreur.
        }
        last_resp_len = (size_t)alen;
        (void)send_pkt(sess_sock, client, last_resp, last_resp_len);
    }

    while (1) { // Boucle infinie pour recevoir les blocs de données.
        uint8_t rbuf[4 + TFTP_BLOCK_SIZE]; // Buffer pour recevoir le paquet DATA.
        struct sockaddr_in from; // Structure pour stocker l'adresse de l'expéditeur.
        socklen_t fromlen = sizeof(from); // Taille de la structure d'adresse.

        ssize_t n = recvfrom(sess_sock, rbuf, sizeof(rbuf), 0, (struct sockaddr*)&from, &fromlen); // Reçoit un paquet.
        if (n < 0) { // Si la réception échoue.
            if (errno == EAGAIN || errno == EWOULDBLOCK) { // Si c'est un timeout.
                retries++; // Incrémente le compteur de tentatives.
                if (retries > cfg->max_retries) { // Si le nombre max de tentatives est atteint.
                    fclose(f); // Ferme le fichier.

                    /* ---------- ---------- ---------- ---------- */
                    // Libérer le verrou en cas d'abandon de la transmission après trop de tentatives
                    tftp_release_file_lock(file_lock, filename, "WRQ");
                    /* ---------- ---------- ---------- ---------- */

                    remove(path);

                    return -1; // Abandonne la transmission.
                }
                (void)send_pkt(sess_sock, client, last_resp, last_resp_len); // Retransmet le dernier ACK.
                continue; // Recommence la boucle d'attente.
            }
            fclose(f); // Ferme le fichier en cas d'autre erreur.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou en cas d'autre erreur réseau
            tftp_release_file_lock(file_lock, filename, "WRQ");
            /* ---------- ---------- ---------- ---------- */

            remove(path);

            return -1; // Retourne une erreur.
        }
        if (!same_peer(&from, client)) { // Si le paquet vient d'un autre client.
            printf("Unknown transfer ID\n"); // Affiche un message de débogage.
            send_error(sess_sock, &from, TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID"); // Envoie une erreur de TID inconnu.
            continue; // Ignore le paquet.
        }

        tftp_packet_view_t pv; // Structure pour l'analyse du paquet.
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue; // Analyse le paquet, ignore si invalide.
	        printf("Bloc %d reçu\n", pv.block); // Affiche un message de débogage.

        if (pv.opcode == TFTP_OP_ERROR) { // Si le client envoie une erreur.
            fclose(f); // Ferme le fichier.

            /* ---------- ---------- ---------- ---------- */
            // Libérer le verrou si le client envoie une erreur
            tftp_release_file_lock(file_lock, filename, "WRQ");
            /* ---------- ---------- ---------- ---------- */

            remove(path);
            return -1; // Termine la session.
        }

        if (pv.opcode != TFTP_OP_DATA) continue; // Si ce n'est pas un paquet DATA, l'ignore.

        // Enforce never using DATA bloc 0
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

/* ---------- ---------- ---------- ---------- ---------- */
/* Fonction exécutée par chaque thread pour gérer un client */
static void* handle_client_thread(void *arg)
{
    tftp_client_thread_args_t *args = (tftp_client_thread_args_t*)arg;
    
    /* Récupérer les arguments */
    int sess_sock = args->sess_sock;
    struct sockaddr_in client = args->client_addr;
    tftp_packet_view_t pv = args->request;
    const tftp_server_cfg_t *cfg = args->cfg;

    /* ---------- ---------- ---------- */
    bool want_bigfile = args->want_bigfile;
    /* ---------- ---------- ---------- */
    
    /* Libérer la mémoire des arguments (on a copié ce dont on a besoin) */
    free(args);

    /* ---------- ---------- ---------- */
    bool bigfile_enabled = want_bigfile;
    /* ---------- ---------- ---------- */
    
    /* Traiter la requête en fonction du type */
    if (pv.opcode == TFTP_OP_RRQ) {
        printf("RRQ reçu\n");
        (void)serve_rrq(cfg, sess_sock, &client, pv.filename, bigfile_enabled);
    }
    else if (pv.opcode == TFTP_OP_WRQ) {
        printf("WRQ reçu\n");
        (void)serve_wrq(cfg, sess_sock, &client, pv.filename, bigfile_enabled);
    }
    else {
        send_error(sess_sock, &client, TFTP_ERR_ILLEGAL_OP, "Unsupported operation");
    }
    
    /* Fermer la socket de session */
    close(sess_sock);
    return NULL;
}
/* ---------- ---------- ---------- ---------- ---------- */

// Boucle principale du serveur qui attend les connexions entrantes.
int tftp_server_run(const tftp_server_cfg_t *cfg)
{
    if (!cfg || cfg->sockfd < 0 || !cfg->root_dir) return -1; // Vérifie la validité de la configuration.

    while (1) { // Boucle infinie pour écouter les nouvelles requêtes.
        uint8_t buf[600]; // Buffer pour recevoir la requête initiale (RRQ/WRQ).
        struct sockaddr_in client; // Structure pour stocker l'adresse du client qui envoie la requête.
        socklen_t clen = sizeof(client); // Taille de la structure d'adresse.

        ssize_t n = recvfrom(cfg->sockfd, buf, sizeof(buf), 0, (struct sockaddr*)&client, &clen); // Attend une requête.
        if (n < 0) { // Si la réception échoue.
            // Si c'est un timeout sur la socket d'écoute, continue simplement d'écouter.
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            // Pour toute autre erreur, la boucle s'arrête.
            //perror("recvfrom(listen)");
            return -1; // Retourne une erreur.
        }

        tftp_packet_view_t pv; // Structure pour analyser le paquet reçu.
        if (tftp_parse_packet(buf, (size_t)n, &pv) < 0) { // Analyse le paquet.
            // Si le paquet est invalide, envoie une erreur au client depuis la socket d'écoute.
            send_error(cfg->sockfd, &client, TFTP_ERR_ILLEGAL_OP, "Illegal TFTP operation");
            continue; // Continue à écouter.
        }

        // Vérifie si le mode de transfert est supporté (seul "octet" l'est).
        if (!tftp_mode_is_supported(pv.mode)) {
            send_error(cfg->sockfd, &client, TFTP_ERR_ILLEGAL_OP, "Only octet mode supported");
            continue; // Ignore la requête.
        }

        // Vérifie si le nom de fichier est "sûr" (ne contient pas ".." par exemple).
        if (!tftp_filename_is_safe(pv.filename)) {
            send_error(cfg->sockfd, &client, TFTP_ERR_ACCESS_VIOLATION, "Unsafe filename");
            continue; // Ignore la requête.
        }

        bool want_bigfile = false;
        const char *bf = tftp_get_option_value(&pv, "bigfile");
        if(bf && strcmp(bf, "1") == 0) want_bigfile = true;
        

        // Crée une nouvelle socket pour la session de transfert (TID du serveur).
        int sess = net_udp_socket();
        if (sess < 0) { // Si la création échoue.
            perror("socket(session)"); // Affiche une erreur système.
            continue; // Continue à écouter sur la socket principale.
        }

        // Définit un timeout de réception pour la socket de session.
        if (net_set_recv_timeout_ms(sess, cfg->timeout_ms) < 0) {
            perror("setsockopt(session)"); // Affiche une erreur système.
            close(sess); // Ferme la socket de session.
            continue; // Continue à écouter.
        }

        // Lie la socket de session à un port éphémère (port 0).
        struct sockaddr_in any = {0}; // Initialise la structure d'adresse.
        any.sin_family = AF_INET; // Définit la famille d'adresses.
        any.sin_addr.s_addr = htonl(INADDR_ANY); // Lie à toutes les interfaces locales.
        any.sin_port = htons(0); // Le système choisira un port libre.

        if (bind(sess, (struct sockaddr*)&any, sizeof(any)) < 0) { // Lie la socket.
            perror("bind(session)"); // Affiche une erreur système.
            close(sess); // Ferme la socket de session.
            continue; // Continue à écouter.
        }

        /* ---------- ---------- ---------- ---------- ---------- */

        /* Préparer les arguments pour le thread */
        tftp_client_thread_args_t *thread_args = malloc(sizeof(tftp_client_thread_args_t));
        if (!thread_args) {
            perror("malloc(thread_args)");
            close(sess);
            continue;
        }
        
        /* Remplir la structure d'arguments */
        thread_args->sess_sock = sess;
        thread_args->client_addr = client;
        thread_args->client_len = clen;
        thread_args->request = pv;  /* Copie de la structure */
        thread_args->cfg = cfg;
        thread_args->want_bigfile = want_bigfile;
        
        /* Créer un thread pour gérer ce client */
        pthread_t tid;
        if (pthread_create(&tid, NULL, handle_client_thread, (void*)thread_args) != 0) {
            perror("pthread_create");
            close(sess);
            free(thread_args);
            continue;
        }
        
        /* Détacher le thread pour qu'il se nettoie automatiquement */
        pthread_detach(tid);
        
        /* ---------- ---------- ---------- ---------- ---------- */
    }

    // Ce code n'est jamais atteint car la boucle est infinie, mais assure la conformité de la fonction.
    return 0;
}