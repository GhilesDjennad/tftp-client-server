#ifndef NET_H
#define NET_H 

#include <stdint.h> /* Pour les types d'entiers de largeur fixe (ex: uint16_t). */
#include <stddef.h> /* Pour les définitions de types courants (ex: size_t). */
#include <netinet/in.h>   /* Inclut la définition de la structure 'struct sockaddr_in' pour les adresses Internet. */

// Crée une socket UDP et la retourne.
int net_udp_socket(void); // Retourne le descripteur de fichier de la socket ou -1 en cas d'erreur.

// Lie une socket UDP à une adresse IP et un port spécifiés.
int net_bind_ipv4(int sockfd, const char *ip, uint16_t port); // 'sockfd' est la socket, 'ip' l'adresse, 'port' le port. Retourne 0 en cas de succès, -1 en cas d'erreur.

// Définit le délai d'attente pour la réception de données sur une socket.
int net_set_recv_timeout_ms(int sockfd, int timeout_ms); // 'sockfd' est la socket, 'timeout_ms' le délai en millisecondes. Retourne 0 en cas de succès, -1 en cas d'erreur.

// Crée une structure 'sockaddr_in' à partir d'une adresse IP et d'un port.
int net_make_ipv4_addr(const char *ip, uint16_t port, struct sockaddr_in *out); // 'ip' est l'adresse, 'port' le port, 'out' la structure à remplir. Retourne 0 en cas de succès, -1 en cas d'erreur.

// Convertit une structure 'sockaddr_in' en une chaîne de caractères lisible (IP:Port).
const char *net_addr_to_str(const struct sockaddr_in *addr, char *out, size_t out_len); // 'addr' est la structure, 'out' le buffer de sortie, 'out_len' sa taille. Retourne un pointeur vers 'out'.

#endif 