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

/* -------------------- Fonction GET (RRQ - Read Request) -------------------- */
int tftp_client_get(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *remote_file,
                    const char *local_file)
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

    // 2) Construire le paquet RRQ (Read Request).
    uint8_t pkt[600]; // Buffer pour le paquet.
    // Construit le paquet RRQ avec le nom du fichier distant et le mode "octet".
    int rrq_len = tftp_build_rrq(pkt, sizeof(pkt), remote_file, "octet");
    // Vérifie si la construction du RRQ a échoué.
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
        uint8_t rbuf[4 + TFTP_BLOCK_SIZE];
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

        // En mode GET, on attend uniquement des paquets DATA.
        if (pv.opcode != TFTP_OP_DATA) {
            // Si ce n'est pas un paquet DATA, on l'ignore.
            continue;
        }

        // Gestion des blocs de données.
        // Si le numéro de bloc du paquet reçu correspond au bloc attendu.
        if (pv.block == expected_block) {
            // écrire data
            if (pv.data_len > 0) {
                // écrit les données dans le fichier.
                size_t w = write(f, pv.data, pv.data_len);
                // Vérifie si l'écriture a échoué ou n'a pas écrit tous les octets.
                if (w != pv.data_len) {//si un problème à empêché le write
                    // Affiche une erreur système.
                    perror("fwrite");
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
            // Incrémente le numéro de bloc attendu.
            expected_block++;

            // fin: dernier DATA < 512
            if (pv.data_len < TFTP_BLOCK_SIZE) {
                // Ferme le fichier local.
                close(f);
                // Retourne 0 pour indiquer un succès.
                return 0; // succès
            }
        }
        // Si le paquet DATA reçu est un doublon du bloc précédent (serveur n'a pas vu notre ACK).
        else if (pv.block == (uint16_t)(expected_block - 1)) {
            // Renvoie l'ACK du bloc précédent.
            uint8_t ack[4];
            // Construit l'ACK pour le bloc précédent.
            int ack_len = tftp_build_ack(ack, sizeof(ack), pv.block);
            // Si l'ACK est construit avec succès, l'envoie au serveur.
            if (ack_len > 0) (void)send_pkt(cfg->sockfd, &serv_tid, ack, (size_t)ack_len);
            // Pas de changement d'état (on attend toujours le même expected_block).
        }
        // Si le bloc reçu est inattendu (ni le bloc actuel, ni le bloc précédent).
        else {
            // On ignore le bloc.
        }
    }
}

/* -------------------- Fonction PUT (WRQ - Write Request) -------------------- */
int tftp_client_put(const tftp_client_cfg_t *cfg,
                    const char *server_ip, int port,
                    const char *local_file,
                    const char *remote_file)
{
    // Vérifie si les pointeurs de configuration et d'informations sur les fichiers/serveurs sont valides.
    if (!cfg || !server_ip || !local_file || !remote_file) return -1;

    // Prépare l'adresse du serveur d'écoute.
    struct sockaddr_in serv_listen;
    // Tente de créer l'adresse IPv4 du serveur.
    if (net_make_ipv4_addr(server_ip, (uint16_t)port, &serv_listen) < 0) {
        // Affiche une erreur si l'adresse du serveur est invalide.
        fprintf(stderr, "Invalid server address\n");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    // Construire le paquet WRQ (Write Request).
    uint8_t pkt[600]; // Buffer pour le paquet.
    // Construit le paquet WRQ avec le nom du fichier distant et le mode "octet".
    int wrq_len = tftp_build_wrq(pkt, sizeof(pkt), remote_file, "octet");
    // Vérifie si la construction du WRQ a échoué.
    if (wrq_len < 0) {
        // Affiche une erreur si la construction du WRQ a échoué.
        fprintf(stderr, "WRQ build failed\n");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    // Ouvrir le fichier local en lecture seule (O_RDONLY).
    int f = open(local_file, O_RDONLY);
    // Vérifie si l'ouverture du fichier a échoué.
    if (f < 0) {
        // Affiche une erreur système.
        perror("open");
        // Retourne -1 pour indiquer un échec.
        return -1;
    }

    // Variables d'état de la Machine à états Finis (FSM).
    struct sockaddr_in serv_tid; // Adresse du serveur "réel" après la 1ère réponse (avec le port éphémère).
    int tid_known = 0; // Indicateur pour savoir si le TID du serveur est connu.

    int retries = 0; // Compteur de tentatives de retransmission.

    // Dernier paquet envoyé (WRQ initial, puis paquets DATA).
    uint8_t last_sent[4 + TFTP_BLOCK_SIZE]; // Buffer pour stocker le dernier paquet envoyé.
    size_t last_len = (size_t)wrq_len; // Longueur du dernier paquet envoyé.
    // Copie le paquet WRQ initial dans 'last_sent'.
    memcpy(last_sent, pkt, last_len);

    // Envoyer le paquet WRQ (vers le port d'écoute initial du serveur).
    if (send_pkt(cfg->sockfd, &serv_listen, pkt, (size_t)wrq_len) < 0) {
        // Affiche une erreur si l'envoi du WRQ échoue.
        perror("sendto(WRQ)");
        // Ferme le fichier local.
        close(f);
        // Retourne -1 pour indiquer un échec.
        return -1;
    }
    //printf("WRQ envoyé \n");

    // On attend l'ACK0 (Acknowledgement pour le paquet WRQ).
    uint16_t next_block_to_send = 1; // Le numéro du prochain bloc de données à envoyer, commence à 1.
	bool last_block = false; // Indique si le dernier bloc de données a été envoyé.
    // Boucle principale pour la réception des paquets ACK ou ERROR.
    while (1) {
        // Structure pour stocker l'adresse de l'expéditeur du paquet.
        struct sockaddr_in from;
        // Buffer de réception.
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

        // Gestion de la première réponse -> fixer le TID du serveur (port éphémère).
        if (!tid_known) {
        	// Vérifie si l'adresse IP de l'expéditeur correspond à celle du serveur initial.
        	if (from.sin_addr.s_addr != serv_listen.sin_addr.s_addr) {
			// Affiche un avertissement si le paquet vient d'une IP inconnue.
			printf("Attention : Paquet reçu d'une IP inconnue. Ignoré.\n");
			// Ignore le paquet et attend le vrai serveur.
			continue; // On n'enregistre PAS le TID, on attend le vrai serveur
 		}
		// Si l'IP est correcte, accepte le nouveau TID.
		serv_tid = from;
		// Marque que le TID est maintenant connu.
		tid_known = 1;
        } else {
            // Si le TID est déjà connu, vérifie que le paquet provient du même pair.
            if (!same_peer(&from, &serv_tid)) {
                // Buffer pour un paquet d'erreur.
                uint8_t epkt[200];//erreurs
                // Construit un paquet d'erreur pour "Unknown transfer ID".
                int elen = tftp_build_error(epkt, sizeof(epkt), TFTP_ERR_UNKNOWN_TID, "Unknown transfer ID");
                // Si le paquet d'erreur est construit avec succès, l'envoie à l'expéditeur inconnu.
                if (elen > 0) (void)send_pkt(cfg->sockfd, &from, epkt, (size_t)elen);
                // Ignore le paquet.
                continue;
            }
        }

        // Parser le paquet reçu.
        tftp_packet_view_t pv;
        // Tente de parser le paquet reçu.
        if (tftp_parse_packet(rbuf, (size_t)n, &pv) < 0) continue;
	      //printf("ACK %d reçu \n",pv.block);
        // Si le paquet reçu est un paquet d'erreur.
        if (pv.opcode == TFTP_OP_ERROR) {
            // Affiche l'erreur TFTP.
            fprintf(stderr, "TFTP ERROR %u: %s\n", (unsigned)pv.errcode, pv.errmsg);
            // Ferme le fichier local.
            close(f);
            // Retourne -1 pour indiquer un échec.
            return -1;
        }

        // En mode PUT, on attend uniquement des paquets ACK.
        if (pv.opcode != TFTP_OP_ACK) {
            // Si ce n'est pas un paquet ACK, on l'ignore.
            continue;
        }

        // L'ACK attendu correspond au bloc (next_block_to_send - 1).
        uint16_t expected_ack = (uint16_t)(next_block_to_send - 1);

        // Si l'ACK reçu correspond à l'ACK attendu et que ce n'est pas le dernier bloc.
        if (pv.block == expected_ack && !last_block ) {
            // OK -> lire et envoyer le prochain bloc de données.
            uint8_t data_buf[TFTP_BLOCK_SIZE]; // Buffer pour les données à lire.
            // Lit un bloc de données du fichier local.
            size_t rd = read(f, data_buf, TFTP_BLOCK_SIZE);

            // Vérifie si la lecture a échoué.
            if ((int)rd < 0) {
                // Affiche une erreur système.
                perror("read");
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }

            uint8_t dpkt[4 + TFTP_BLOCK_SIZE]; // Buffer pour le paquet DATA.
            // Construit le paquet DATA avec le numéro de bloc et les données lues.
            int dlen = tftp_build_data(dpkt, sizeof(dpkt), next_block_to_send, data_buf, rd);
            // Vérifie si la construction du paquet DATA a échoué.
            if (dlen < 0) {
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }

            // Envoie le paquet DATA au serveur.
            if (send_pkt(cfg->sockfd, &serv_tid, dpkt, (size_t)dlen) < 0) {
                // Affiche une erreur si l'envoi du DATA échoue.
                perror("sendto(DATA)");
                // Ferme le fichier local.
                close(f);
                // Retourne -1 pour indiquer un échec.
                return -1;
            }
            //printf("Data block %d envoyé\n",next_block_to_send);

            // Copie le paquet DATA envoyé dans 'last_sent' pour d'éventuelles retransmissions.
            memcpy(last_sent, dpkt, (size_t)dlen);
            // Met à jour la longueur du dernier paquet envoyé.
            last_len = (size_t)dlen;

            // Rinitialise le compteur de tentatives.
            retries = 0;

            // Si le nombre d'octets lus est inférieur à la taille de bloc -> c'est le dernier bloc de données.
            if (rd < TFTP_BLOCK_SIZE) {
                // Marque que le dernier bloc a été envoyé, il faut attendre l'ACK final.
                last_block = true;
                //printf("on est dans le bloc rd < 512\n");
                // Incrémente le numéro de bloc à envoyer (pour l'ACK final).
                next_block_to_send++;
            } else {
                // Incrémente le numéro de bloc à envoyer.
                next_block_to_send++;
            }
        }
        // Si l'ACK reçu est un doublon d'un ACK ancien (serveur n'a pas vu le dernier DATA).
        else if (pv.block == (uint16_t)(expected_ack - 1)) {
            // On ignore l'ACK dupliqué.
        }
        // Si l'ACK est inattendu.
        else {
            // On ignore l'ACK.
        }

        // Condition de fin pour le mode PUT:
        // Quand le dernier paquet DATA (taille < 512) a été envoyé, on attend l'ACK correspondant.
        // On vérifie si le dernier paquet envoyé était un DATA et s'il était de taille inférieure à un bloc complet.
        tftp_packet_view_t last;
        // Parse le dernier paquet envoyé.
        if (tftp_parse_packet(last_sent, last_len, &last) == 0 &&
            last.opcode == TFTP_OP_DATA &&
            last.data_len < TFTP_BLOCK_SIZE)
        {
            // Si on reçoit l'ACK du même bloc que le dernier DATA envoyé, la transmission est terminée.
            if (pv.opcode == TFTP_OP_ACK && pv.block == last.block) {
                // Ferme le fichier local.
                close(f);
                // Retourne 0 pour indiquer un succès.
                return 0;
            }
        }
    }
}