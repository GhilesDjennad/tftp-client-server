/**
 * @file main.c
 * @brief Point d'entrée principal pour l'exécutable du serveur TFTP.
 *
 * Ce fichier gère l'initialisation du serveur, y compris l'analyse des arguments
 * de la ligne de commande, la création de la socket réseau, et le lancement
 * de la boucle principale du serveur.
 */

#define _XOPEN_SOURCE 600

#include <stdio.h>     // Pour les fonctions d'entrée/sortie standard (printf, fprintf)
#include <stdlib.h>    // Pour les fonctions utilitaires (atoi, exit)
#include <string.h>    // Pour les fonctions de manipulation de chaînes
#include <unistd.h>    // Pour la fonction close()
#include <ctype.h>     // Pour la fonction isdigit()

#include <sys/socket.h> // Pour les définitions de sockets
#include <netinet/in.h> // Pour les structures d'adresses Internet

#include "tftp.h"      // Contient les définitions des structures et constantes TFTP
#include "net.h"       // Contient les fonctions utilitaires réseau

/**
 * @brief Vérifie si une chaîne de caractères représente un nombre entier non négatif.
 *
 * @param s La chaîne à vérifier.
 * @return 1 si la chaîne est un nombre, 0 sinon.
 */
static int is_number(const char *s)
{
    // Si la chaîne est nulle ou vide, ce n'est pas un nombre.
    if (!s || !*s) return 0;
    // Parcourt chaque caractère de la chaîne.
    for (; *s; s++) {
        // Si un caractère n'est pas un chiffre, la chaîne n'est pas un nombre.
        if (!isdigit((unsigned char)*s)) return 0;
    }
    // Si tous les caractères sont des chiffres, c'est un nombre.
    return 1;
}

/**
 * @brief Affiche les instructions d'utilisation du programme.
 *
 * @param prog Le nom de l'exécutable (argv[0]).
 */
static void usage(const char *prog)
{
    // Affiche sur la sortie d'erreur standard comment utiliser le serveur.
    fprintf(stderr,
        "Usage:\n"
        "  %s [port] [root_dir]\n\n"
        "Examples:\n"
        "  %s\n"
        "  %s 6969\n"
        "  %s 6969 ./tftp_root\n",
        prog, prog, prog, prog);
}

/**
 * @brief Fonction principale du serveur TFTP.
 *
 * @param argc Le nombre d'arguments de la ligne de commande.
 * @param argv Le tableau des arguments de la ligne de commande.
 * @return 0 en cas de succès, 1 en cas d'erreur.
 */
int main(int argc, char *argv[])
{
    // Port par défaut pour le service TFTP (69).
    int port = TFTP_PORT;
    // Répertoire racine par défaut pour le stockage des fichiers TFTP.
    const char *root_dir = "./TFTP_FILES";

    // Traitement des arguments de la ligne de commande.
    // Si au moins un argument est fourni (le port).
    if (argc >= 2) {
        // Vérifie si le premier argument est un nombre valide.
        if (!is_number(argv[1])) {
            usage(argv[0]); // Affiche l'usage et quitte si ce n'est pas un nombre.
            return 1;
        }
        // Convertit l'argument du port en entier.
        port = atoi(argv[1]);
        // Valide la plage du port (1-65535).
        if (port <= 0 || port > 65535) {
            fprintf(stderr, "Invalid port: %s\n", argv[1]);
            return 1;
        }
    }

    // Si un deuxième argument est fourni (le répertoire racine).
    if (argc >= 3) {
        root_dir = argv[2];
    }

    // Si plus de deux arguments sont fournis, c'est une erreur.
    if (argc > 3) {
        usage(argv[0]);
        return 1;
    }

    // Crée une socket UDP pour le serveur.
    int sock = net_udp_socket();
    if (sock < 0) {
        perror("socket"); // Affiche une erreur si la création de la socket échoue.
        return 1;
    }

    // Définit un timeout pour les opérations de réception sur la socket.
    if (net_set_recv_timeout_ms(sock, TFTP_DEFAULT_TIMEOUT_MS) < 0) {
        perror("setsockopt(SO_RCVTIMEO)");
        close(sock);
        return 1;
    }

    // Lie la socket à l'adresse IP 0.0.0.0 et au port spécifié.
    // 0.0.0.0 (INADDR_ANY) signifie que le serveur écoutera sur toutes les interfaces réseau disponibles.
    if (net_bind_ipv4(sock, "0.0.0.0", (uint16_t)port) < 0) {
        perror("bind");
        close(sock);
        return 1;
    }

    // Affiche un message indiquant que le serveur est prêt.
    fprintf(stderr, "TFTP server listening on UDP port %d (root_dir=%s)\n", port, root_dir);

    // Configure les paramètres du serveur TFTP.
    tftp_server_cfg_t cfg = {
        .sockfd = sock,                         // Descripteur de la socket.
        .timeout_ms = TFTP_DEFAULT_TIMEOUT_MS,  // Timeout pour les retransmissions.
        .max_retries = TFTP_MAX_RETRIES,        // Nombre maximum de tentatives.
        .root_dir = root_dir                    // Répertoire racine des fichiers.
    };

    // Lance la boucle principale du serveur (implémentée dans tftp_server.c).
    int ret = tftp_server_run(&cfg);

    // Ferme la socket avant de quitter le programme.
    close(sock);
    // Retourne 0 si le serveur s'est terminé normalement, 1 sinon.
    return (ret == 0) ? 0 : 1;
}
