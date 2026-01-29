// Inclure le fichier d'en-tête "net.h" qui contient les déclarations des fonctions réseau.
#include "net.h"

// Inclure la bibliothèque standard d'entrée/sortie pour les fonctions comme printf.
#include <stdio.h>
// Inclure la bibliothèque de manipulation de chaînes de caractères pour les fonctions comme memset, strcmp.
#include <string.h>
// Inclure la bibliothèque des numéros d'erreur système (errno).
#include <errno.h>

// Inclure la bibliothèque pour les fonctions Unix standard comme close.
#include <unistd.h>
// Inclure la bibliothèque pour les fonctions de conversion d'adresses réseau (inet_pton, inet_ntop).
#include <arpa/inet.h>
// Inclure la bibliothèque pour les fonctions de gestion des sockets.
#include <sys/socket.h>
// Inclure la bibliothèque pour les structures d'adresses Internet (IPv4, IPv6).
#include <netinet/in.h>


/* Fonction pour la création d'une socket UDP IPv4 */
int net_udp_socket (void){
    // Crée une socket de type DGRAM (UDP) pour le domaine AF_INET (IPv4).
	int s = socket(AF_INET, SOCK_DGRAM, 0);
    // Retourne le descripteur de la socket.
	return s;
}

/* Fonction pour remplir une structure sockaddr_in avec une adresse IP et un port */
int net_make_ipv4_addr(const char *ip, uint16_t port, struct sockaddr_in *out){
	/*1. SCURIT : On vrifie que les pointeurs fournis existent bien en mmoire.*/
    // Vrifie si les pointeurs 'out' ou 'ip' sont nuls.
	if(!out || !ip) return -1;
    // Initialise tous les champs de la structure 'out' à zéro.
	memset(out, 0, sizeof(*out));
    // Définit la famille d'adresses à AF_INET (IPv4).
	out->sin_family = AF_INET;
    // Convertit le numéro de port de l'ordre des octets de l'hôte à l'ordre des octets du réseau.
	out->sin_port = htons(port);
    // Convertit l'adresse IP textuelle (chaîne) en format binaire et la stocke dans 'out->sin_addr'.
	int r = inet_pton(AF_INET, ip, &out->sin_addr);//inet_pton retourne 1 si OK, 0 si IP invalide, -1 si erreur, et elle assigne directement l'ip dans out->sin_addr
    // Vérifie si la conversion de l'adresse IP a échoué.
	if (r != 1) return -1;
    // Retourne 0 pour indiquer le succès.
	return 0;
}

/* Fonction pour lier une socket UDP à une adresse IP et un port spécifiés */
/* L'adresse IP peut être "0.0.0.0" pour écouter sur toutes les interfaces */
int net_bind_ipv4(int sockfd, const char *ip, uint16_t port){
    // Vérifie si le descripteur de socket est valide ou si le pointeur 'ip' est nul.
	if (sockfd < 0 || !ip) return -1;
    // Déclare une structure sockaddr_in pour l'adresse.
	struct sockaddr_in addr;
    // Tente de créer l'adresse IPv4.
	if (net_make_ipv4_addr(ip, port, &addr) < 0) return -1;
    // Définit une option pour SO_REUSEADDR.
	int opt = 1;
    // Définit l'option SO_REUSEADDR pour permettre la réutilisation immédiate de l'adresse et du port.
	(void)setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
	/*L'option SO_REUSEADDR dit au système d'exploitation : "Si je relance mon programme, permets-moi d'utiliser ce port immédiatement, même si une ancienne connexion est encore
	en train de se fermer proprement. parceque linux garde le port bloqué pendant 1min   2min donc avec ça il autorise   reprendre le port tout de suite"*/
    // Lie la socket à l'adresse spécifiée.
	if (bind(sockfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        // Retourne -1 si la liaison échoue.
		return -1;
    	}
    // Retourne 0 pour indiquer le succès.
    	return 0;
}

// Fonction pour définir un timeout de réception sur une socket.
int net_set_recv_timeout_ms(int sockfd, int timeout_ms)
{
    // Vérifie si le descripteur de socket est valide.
	if (sockfd < 0) return -1;
    // Assure que le timeout n'est pas négatif.
	if (timeout_ms < 0) timeout_ms = 0;
	/* 2500 ms*/
    // Déclare une structure timeval pour le timeout.
	struct timeval tv;
    // Calcule les secondes pour le timeout.
	tv.tv_sec = timeout_ms / 1000; // 2 secondes
    // Calcule les microsecondes pour le timeout.
	tv.tv_usec = (timeout_ms % 1000) * 1000; // et 500 ms

    // Définit l'option SO_RCVTIMEO sur la socket.
	if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        /* Si la socket ne reçoit rien dans le délai prévu dans la structure tv, elle arrête d'attendre */
        // Retourne -1 si la définition du timeout échoue.
	    return -1;
	}
    // Retourne 0 pour indiquer le succès.
	return 0;
}

// Fonction pour convertir une adresse réseau (sockaddr_in) en une chaîne de caractères lisible.
const char *net_addr_to_str(const struct sockaddr_in *addr, char *out, size_t out_len)
{
/* c'est pour comprendre l'@ d'emmitteur */
    // Vérifie si les pointeurs 'addr', 'out' sont nuls ou si la longueur de sortie est zéro.
	if (!addr || !out || out_len == 0) return NULL;

    // Déclare un buffer pour l'adresse IP en format texte.
	char ipstr[INET_ADDRSTRLEN];
    // Convertit l'adresse IP binaire en format texte.
	const char *p = inet_ntop(AF_INET, &addr->sin_addr, ipstr, sizeof(ipstr));
    // Retourne NULL si la conversion de l'adresse IP échoue.
	if (!p) return NULL;

    // Convertit le port de l'ordre des octets du réseau à l'ordre des octets de l'hôte.
	uint16_t port = ntohs(addr->sin_port);
    // Formate l'adresse IP et le port dans la chaîne de sortie.
	snprintf(out, out_len, "%s:%u", ipstr, (unsigned)port);
    // Retourne le pointeur vers la chaîne de sortie.
	return out;
}