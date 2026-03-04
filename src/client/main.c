#define _XOPEN_SOURCE 600

// Inclure la bibliothèque d'entrée/sortie standard pour les fonctions comme fprintf.
#include <stdio.h>
// Inclure la bibliothèque standard pour les fonctions comme exit, atoi.
#include <stdlib.h>
// Inclure la bibliothèque de manipulation de chaînes de caractères pour les fonctions comme strcmp, strrchr.
#include <string.h>
// Inclure la bibliothèque pour les fonctions standard UNIX comme close.
#include <unistd.h>
// Inclure la bibliothèque pour les fonctions de classification de caractères comme isdigit.
#include <ctype.h>
// Inclure le fichier d'en-tête pour les définitions du protocole TFTP.
#include "tftp.h"
// Inclure le fichier d'en-tête pour les fonctions réseau personnalisées.
#include "net.h"

// Définition d'une fonction statique pour afficher les instructions d'utilisation.
static void usage(const char *prog)
{
    // Affiche sur la sortie d'erreur standard le format d'utilisation correct.
    fprintf(stderr,
        // Chaîne de format pour les instructions d'utilisation.
        "Usage:\n"
        // Utilisation pour la commande 'get'.
        "  %s get <server_ip> <remote_file> [local_file] [port] [--bigfile] [--windowsize <N>]\n"
        // Utilisation pour la commande 'put'.
        "  %s put <server_ip> <local_file>  [remote_file] [port] [--bigfile] [--windowsize <N>]\n",
        // Le nom du programme.
        prog, prog);
// Fin de la fonction usage.
}

// Fonction pour extraire le nom de fichier d'un chemin complet.
static const char *basename_simple(const char *path)
{
    // Recherche la dernière occurrence du caractère '/' dans le chemin.
    const char *slash = strrchr(path, '/');
    // Si un slash est trouvé, retourne la partie de la chaîne après le slash, sinon retourne le chemin original.
    return slash ? (slash + 1) : path;
}

// Fonction pour vérifier si une chaîne de caractères est un nombre entier positif.
static int is_number(const char *s)
{
    // Si la chaîne est nulle ou vide, ce n'est pas un nombre.
    if (!s || !*s) return 0;
    // Boucle sur chaque caractère de la chaîne.
    for (; *s; s++) {
        // Si un caractère n'est pas un chiffre, la chaîne n'est pas un nombre.
        if (!isdigit((unsigned char)*s)) return 0;
    }
    // Si tous les caractères sont des chiffres, la chaîne est un nombre.
    return 1;
}

/* ---------- ---------- ---------- */
static int is_bigfile_flag(const char *s){
    return s && strcmp(s, "--bigfile") == 0;
}

static int is_windowsize_flag(const char *s){
    return s && strcmp(s, "--windowsize") == 0;
}
/* ---------- ---------- ---------- */

// Début de la fonction principale du programme.
int main (int argc, char *argv[]){
    // Vérifie si le nombre d'arguments est inférieur à 4.
	if (argc < 4) {
        // Si c'est le cas, affiche les instructions d'utilisation.
        usage(argv[0]);
        // Et retourne 1 pour indiquer une erreur.
        return 1;
    // Fin de la condition.
    	}
    // Rcupre le mode d'opration ('get' ou 'put') depuis le deuxime argument.
	const char *mode = argv[1]; // c'est quelle action soit put soit get
    // Rcupre l'adresse IP du serveur depuis le troisime argument.
	const char *server_ip = argv[2]; //l'@ip de serveur

    /* ---------- ---------- ---------- */
    int want_bigfile = 0;
    int want_windowsize = 0;
    int windowsize_value = 1;

    /* Parse depuis la fin : --bigfile / --windowsize N */
    while(argc > 1){
        if(is_bigfile_flag(argv[argc - 1])){
            want_bigfile = 1;
            argc--;
            continue;
        }
        if(argc >= 3 && is_windowsize_flag(argv[argc - 2]) && is_number(argv[argc - 1])){
            want_windowsize = 1;
            windowsize_value = atoi(argv[argc - 1]);
            if(windowsize_value <= 0){
                fprintf(stderr, "Error: windowsize must be > 0\n");
                return 1;
            }
            argc -=2;
            continue;
        }
        break;
    }
    /* ---------- ---------- ---------- */

    // Initialise le port avec la valeur par défaut du TFTP (69).
	int port = TFTP_PORT; // 69 par défaut
    // Vérifie si un numéro de port est fourni comme dernier argument.
	if (argc >= 5 && is_number(argv[argc - 1])) {
        // Si c'est le cas, convertit l'argument du port en entier.
		port = atoi(argv[argc - 1]);
        // Vérifie si le port n'est pas 6969 (une contrainte spécifique de ce client).
		if(port != 6969 ){
            // Affiche un message d'erreur si le port n'est pas supporté.
			fprintf(stderr, "Error: This TFTP client only supports the standard port 69.\n");
            // Retourne 1 pour indiquer une erreur.
			return 1;
		}
        // Décrément le nombre d'arguments car le port a été traité.
		argc--; //je élémine ça pour pouvoir récupérer le nom de fichier local si il existe
	}

    // Crée un socket UDP pour la communication réseau.
	int sock = net_udp_socket();
    // Vérifie si la création du socket a échoué.
	if (sock < 0) {
        // Si c'est le cas, affiche une erreur système.
		perror("socket");
        // Et retourne 1 pour indiquer une erreur.
		return 1;
   	}
   	
   	// Définit un timeout pour la réception sur le socket.
   	if (net_set_recv_timeout_ms(sock, TFTP_DEFAULT_TIMEOUT_MS) < 0) {
        // Si la configuration du timeout échoue, affiche une erreur systême.
		perror("setsockopt(SO_RCVTIMEO)");
        // Ferme le socket avant de quitter.
		close(sock);
        // Et retourne 1 pour indiquer une erreur.
		return 1;
    	}
    	
    	// Configure la structure de configuration du client TFTP.
    	tftp_client_cfg_t cfg = {
        // Assigne le descripteur de fichier du socket.
    		.sockfd = sock,
        // Assigne le timeout par défaut en millisecondes.
    		.timeout_ms = TFTP_DEFAULT_TIMEOUT_MS,
        // Assigne le nombre maximum de tentatives.
    		.max_retries = TFTP_MAX_RETRIES
    	};
    	// Initialise la variable de retour à -1 ( échec par défaut).
    	int ret = -1; //initialisation a -1 car à la fin je vérifie si ret = 0 ou 1
    	
    	// Vérifie si le mode est 'get'.
    	if (strcmp(mode, "get") == 0) {
            // Vérifie le nombre correct d'arguments pour 'get'.
    		if(argc < 4 || argc > 5){
            // Si incorrect, affiche l'utilisation.
			usage(argv[0]);
            // Ferme le socket.
			close(sock);
            // Et retourne une erreur.
			return 1;
    		}
            // Récupère le nom du fichier distant depuis le 4ème argument.
    		const char *remote = argv[3];
            // Détermine le nom du fichier local : soit le 5ème argument, soit le nom de base du fichier distant.
    		const char *local = (argc == 5)? argv[4] : basename_simple(remote);
            // Vérifie si la longueur du nom de fichier distant dépasse la limite.
    		if (strlen(remote) >= TFTP_MAX_FILENAME) {
            // Affiche une erreur si le nom de fichier est trop long.
		    fprintf(stderr, "Filename too long (max %d characters)\n", TFTP_MAX_FILENAME - 1);
            // Ferme le socket.
		    close(sock);
            // Et retourne une erreur.
		    return 1;
		}
            // Appelle la fonction client TFTP pour obtenir le fichier.
        fprintf(stderr, "DEBUG: get: want_bigfile=%d want_windowsize=%d windowsize_value=%d\n", want_bigfile, want_windowsize, windowsize_value);
        ret = tftp_client_get(&cfg, server_ip, port, remote, local, want_bigfile, want_windowsize, windowsize_value);
        // Sinon, vrifie si le mode est 'put'.
    	}else if (strcmp(mode, "put") == 0) {
            // Vrifie le nombre correct d'arguments pour 'put'.
    		if(argc < 4 || argc > 5){
                // Si incorrect, affiche l'utilisation.
    			usage(argv[0]);
                // Ferme le socket.
    			close(sock);
                // Et retourne une erreur.
    			return 1;
    		}
            // Récupère le nom du fichier local depuis le 4ème argument.
    		const char *local = argv[3];
            // Détermine le nom du fichier distant : soit le 5ème argument, soit le nom de base du fichier local.
    		const char *remote = (argc == 5) ? argv[4] : basename_simple(local);
            // Vérifie si la longueur des noms de fichiers dépasse la limite.
    		if (strlen(local) >= TFTP_MAX_FILENAME || strlen(remote) >= TFTP_MAX_FILENAME) {
            // Affiche une erreur si un nom de fichier est trop long.
		    fprintf(stderr, "Filename too long (max %d characters)\n", TFTP_MAX_FILENAME - 1);
            // Ferme le socket.
		    close(sock);
            // Et retourne une erreur.
		    return 1;
		}
            // Appelle la fonction client TFTP pour envoyer le fichier.
        fprintf(stderr, "DEBUG: put: want_bigfile=%d want_windowsize=%d windowsize_value=%d\n", want_bigfile, want_windowsize, windowsize_value);
        ret = tftp_client_put(&cfg, server_ip, port, local, remote, want_bigfile, want_windowsize, windowsize_value);
        // Si le mode n'est ni 'get' ni 'put'.
    	}else{
            // Affiche les instructions d'utilisation.
    		usage(argv[0]);
            // Ferme le socket.
		close(sock);
            // Et retourne une erreur.
		return 1;
    	}
        // Ferme le socket après la fin de l'opération.
    	close(sock);
        // Retourne 0 si l'opération a réussi (ret == 0), sinon 1.
    	return (ret == 0) ? 0 : 1;//ici on récupère la valeur de retour de soit put ou get
// Fin de la fonction main.
}