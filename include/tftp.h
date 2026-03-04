/* Le but de ce fichier : définir les structures de données, les constantes et les prototypes de fonctions
 * utilisés par le client et le serveur TFTP, afin d'éviter la duplication de code et d'assurer la cohérence. */

#ifndef TFTP_H 
#define TFTP_H 

#include <stdint.h> /* Pour les types d'entiers de largeur fixe (ex: uint16_t, uint8_t). */
#include <stddef.h> /* Pour les définitions de types courants (ex: size_t). */
#include <stdbool.h> /* Pour le type booléen (true/false). */
#include <pthread.h> /* Pour les primitives de synchronisation (rwlock) utilisées dans la gestion des fichiers. */
#include <netinet/in.h> /* Pour struct sockaddr_in */

#define TFTP_PORT               69 /* Définit le port UDP standard pour les requêtes TFTP (initiales). */
#define TFTP_BLOCK_SIZE         512 /* Définit la taille standard d'un bloc de données TFTP en octets. */

#define TFTP_DEFAULT_TIMEOUT_MS 2000   /* Définit le délai d'attente par défaut en millisecondes pour une réponse. */
#define TFTP_MAX_RETRIES        5      /* Définit le nombre maximum de tentatives de retransmission avant d'abandonner. */

/* Définitions des tailles maximales pour les éléments des paquets TFTP. */
#define TFTP_MAX_FILENAME       256 /* Taille maximale du nom de fichier en octets. */
#define TFTP_MAX_MODE           16 /* Taille maximale du mode de transfert (ex: "octet"). */
#define TFTP_MAX_ERRMSG         128 /* Taille maximale du message d'erreur. */

/* ---------- ---------- ---------- */
/* Options (RFC2347)*/
#define TFTP_MAX_OPTIONS         8 /* Nombre maximum d'options TFTP supportées dans un paquet RRQ/WRQ. */
#define TFTP_MAX_OPT_KEY        32 /* Taille maximale du nom d'une option. */
#define TFTP_MAX_OPT_VAL        64 /* Taille maximale de la valeur d'une option. */
/* ---------- ---------- ---------- */

#define TFTP_MAX_PACKET_SIZE    (4 + TFTP_BLOCK_SIZE) /* Taille maximale d'un paquet DATA (2 octets opcode, 2 octets block#, 512 octets data). */
#define TFTP_MAX_BLOCK_NUMBER   65535 /* Nombre maximal de blocs (2^16 - 1) supporté par TFTP. */

/* Énumération des opcodes des paquets TFTP. */
typedef enum {
    TFTP_OP_RRQ   = 1, /* Opcode pour une demande de lecture (Read Request). */
    TFTP_OP_WRQ   = 2, /* Opcode pour une demande d'écriture (Write Request). */
    TFTP_OP_DATA  = 3, /* Opcode pour un paquet de données. */
    TFTP_OP_ACK   = 4, /* Opcode pour un acquittement (acknowledgement). */
    TFTP_OP_ERROR = 5, /* Opcode pour un paquet d'erreur. */
    /* ---------- ---------- ---------- */
    TFTP_OP_OACK  = 6  /* Opcode pour un paquet d'acquittement d'options (Option Acknowledgement, RFC2347). */
    /* ---------- ---------- ---------- */
} tftp_opcode_t; /* Définit un type pour les opcodes TFTP. */

/* Énumération des codes d'erreur TFTP, selon la RFC 1350. */
typedef enum {
    TFTP_ERR_UNDEF            = 0, /* Erreur non définie, voir le message d'erreur (si présent). */
    TFTP_ERR_FILE_NOT_FOUND   = 1, /* Fichier non trouvé. */
    TFTP_ERR_ACCESS_VIOLATION = 2, /* Violation des droits d'accès. */
    TFTP_ERR_DISK_FULL        = 3, /* Disque plein ou allocation dépassée. */
    TFTP_ERR_ILLEGAL_OP       = 4, /* Opération TFTP illégale. */
    TFTP_ERR_UNKNOWN_TID      = 5, /* ID de transfert (TID) inconnu. */
    TFTP_ERR_FILE_EXISTS      = 6, /* Le fichier existe déjà (pour WRQ). */
    TFTP_ERR_NO_SUCH_USER     = 7  /* Aucun utilisateur de ce type (obsolète dans la RFC, mais conservé). */
} tftp_errcode_t; /* Définit un type pour les codes d'erreur TFTP. */

/* ---------- ---------- ---------- */
typedef struct {
    char key[TFTP_MAX_OPT_KEY]; /* Le nom de l'option. */
    char val[TFTP_MAX_OPT_VAL]; /* La valeur de l'option. */
} tftp_option_kv_t; /* Définit un type pour une paire clé-valeur d'option TFTP. */
/* ---------- ---------- ---------- */

/* Structure pour visualiser un paquet TFTP analysé (unpack). */
typedef struct {

    tftp_opcode_t opcode; /* Le type d'opération (RRQ, WRQ, DATA, ACK, ERROR) du paquet. */

    uint16_t block; /* Le numéro de bloc (utilisé pour les paquets DATA et ACK). */

    tftp_errcode_t errcode; /* Le code d'erreur (utilisé pour les paquets ERROR). */
    char errmsg[TFTP_MAX_ERRMSG]; /* Le message d'erreur associé (utilisé pour les paquets ERROR). */

    /* Champs spécifiques aux paquets RRQ / WRQ. */
    char filename[TFTP_MAX_FILENAME]; /* Le nom du fichier demandé ou à transférer. */
    char mode[TFTP_MAX_MODE]; /* Le mode de transfert (ex: "octet" ou "netascii"). */

    /* Champs spécifiques aux paquets DATA. */
    const uint8_t *data;   /* Un pointeur vers le début des données brutes dans le buffer de réception. */
                           /* Cela évite de copier les 512 octets à chaque fois, économisant des ressources. */
    size_t data_len; /* La longueur des données contenues dans le paquet DATA. */

    /* ---------- ---------- ---------- */
    /* Champs spécifiques aux paquets OACK. */
    tftp_option_kv_t options[TFTP_MAX_OPTIONS]; /* Tableau pour stocker les options négociées (RFC2347). */
    size_t options_count; /* Le nombre d'options présentes dans le paquet OACK. */
    /* ---------- ---------- ---------- */

} tftp_packet_view_t; /* Définit un type pour la vue analysée d'un paquet TFTP. */

/*---------------------------------------------------------------------------------------------------------------------*/

/* Fonctions de construction de paquets TFTP (pack).
   Elles retournent le nombre d'octets écrits dans le buffer, ou -1 en cas d'erreur.
   'buf_len' est la capacité maximale du buffer 'buf'. */
   
	/* Fonctions de construction spécifiques au client TFTP (mais utilisables par le serveur pour répondre). */
int tftp_build_rrq(uint8_t *buf, size_t buf_len, /* Construit un paquet RRQ (Read Request). */
                   const char *filename, const char *mode); /* Prend le nom de fichier et le mode. */

int tftp_build_wrq(uint8_t *buf, size_t buf_len, /* Construit un paquet WRQ (Write Request). */
                   const char *filename, const char *mode); /* Prend le nom de fichier et le mode. */
        
/* ---------- ---------- ---------- */
int tftp_build_rrq_opts(uint8_t *buf, size_t buf_len, /* Construit un paquet RRQ avec options (RFC2347). */
                        const char *filename, const char *mode, /* Prend le nom de fichier et le mode. */
                        const tftp_option_kv_t *opts, size_t nopts); /* Prend un tableau d'options et leur nombre. */

int tftp_build_wrq_opts(uint8_t *buf, size_t buf_len, /* Construit un paquet WRQ avec options (RFC2347). */
                        const char *filename, const char *mode, /* Prend le nom de fichier et le mode. */
                        const tftp_option_kv_t *opts, size_t nopts); /* Prend un tableau d'options et leur nombre. */

int tftp_build_oack(uint8_t *buf, size_t buf_len, /* Construit un paquet OACK (Option Acknowledgement). */
                     const tftp_option_kv_t *opts, size_t nopts); /* Prend un tableau d'options et leur nombre. */
/* ---------- ---------- ---------- */
                   
	/* Fonctions de construction utilisées par les deux côtés (client et serveur). */
int tftp_build_data(uint8_t *buf, size_t buf_len, /* Construit un paquet DATA. */
                    uint16_t block, const uint8_t *data, size_t data_len); /* Prend le numéro de bloc et les données. */
	
int tftp_build_ack(uint8_t *buf, size_t buf_len, uint16_t block); /* Construit un paquet ACK (acquittement). */

int tftp_build_error(uint8_t *buf, size_t buf_len, /* Construit un paquet ERROR. */
                     tftp_errcode_t code, const char *msg); /* Prend le code et le message d'erreur. */
                     
/*---------------------------------------------------------------------------------------------------------------------*/

/* Fonction d'analyse (unpack).
   Analyse un paquet contenu dans 'buf' (de longueur 'len') et remplit la structure 'out'.
   NOTE IMPORTANTE : 'out->data' pointe directement dans le buffer 'buf'.
   Par conséquent, 'buf' doit rester valide et inchangé tant que 'out' est utilisé. */
int tftp_parse_packet(const uint8_t *buf, size_t len, tftp_packet_view_t *out);

/* Définition de la structure de configuration pour le client TFTP. */
typedef struct {
    int sockfd;                 /* Le descripteur de socket UDP utilisé par le client. */
    int timeout_ms;             /* Le délai d'attente en millisecondes pour la réception. */
    int max_retries;            /* Le nombre maximum de retransmissions avant d'échouer. */
} tftp_client_cfg_t; /* Définit un type pour la configuration du client TFTP. */

/* Fonction pour le téléchargement de fichiers (GET). */
int tftp_client_get(const tftp_client_cfg_t *cfg, /* Pointeur vers la configuration du client. */
                    const char *server_ip, /* L'adresse IP du serveur TFTP. */
                    int port, /* Le port du serveur TFTP. */
                    const char *remote_file, /* Le nom du fichier sur le serveur. */
                    const char *local_file, /* Le nom sous lequel enregistrer le fichier localement. */
                    int want_bigfile, /* Pour savoir si le client veut un bigfile */
                    int want_windowsize, /* Pour savoir si le client veut windowsize */
                    int windowsize_value); /* Pour la valeur souhaitée pour windosize */

/* Fonction pour l'envoi de fichiers (PUT). */
int tftp_client_put(const tftp_client_cfg_t *cfg, /* Pointeur vers la configuration du client. */
                    const char *server_ip, /* L'adresse IP du serveur TFTP. */
                    int port, /* Le port du serveur TFTP. */
                    const char *local_file, /* Le nom du fichier local à envoyer. */
                    const char *remote_file, /* Le nom sous lequel enregistrer le fichier sur le serveur. */
                    int want_bigfile, /* Pour savoir si le client veut un bigfile */
                    int want_windowsize, /* Pour savoir si le client veut windowsize */
                    int windowsize_value); /* Pour la valeur souhaitée pour windosize */

/* Définition de la structure de configuration pour le serveur TFTP. */
typedef struct {
    int sockfd;                 /* Le descripteur de socket UDP principal du serveur (généralement sur le port 69). */
    int timeout_ms;             /* Le délai d'attente en millisecondes pour la réception. */
    int max_retries;            /* Le nombre maximum de retransmissions avant d'échouer. */
    const char *root_dir;       /* Le répertoire racine où le serveur stocke les fichiers. */
} tftp_server_cfg_t; /* Définit un type pour la configuration du serveur TFTP. */

/* --------- ---------- ---------- ---------- ---------- */

/* Structure pour passer les arguments au thread de gestion du client */
typedef struct {
    int sess_sock; /* La socket de session dédiée à ce client. */
    struct sockaddr_in client_addr; /* L'adresse du client. */
    socklen_t client_len; /* La taille de la structure d'adresse du client. */
    tftp_packet_view_t request; /* La requête initiale. */
    const tftp_server_cfg_t *cfg; /* Pointeur vers la configuration du serveur. */ 
    bool want_bigfile; /* Indique si le client a demandé une option de transfert de fichier de grande taille (RFC2347). */ 
    int want_windowsize; /* Indique si le client a demandé une option windowsize */
    int windowsize_value; /* Indique la valeur du windowsize que le client a demandé */
} tftp_client_thread_args_t; 

/* Structure pour gérer les rwlock par fichier (liste chaînée) */
typedef struct tftp_file_lock_entry {
    char filename[TFTP_MAX_FILENAME]; // Le nom du fichier associé à ce verrou.
    pthread_rwlock_t rwlock; // Le verrou de lecture/écriture pour ce fichier.
    struct tftp_file_lock_entry *next; // Pointeur vers l'entrée suivante dans la liste.
} tftp_file_lock_entry_t;

/* ---------- ---------- ---------- ---------- ---------- */

/* Fonction qui démarre la boucle principale du serveur TFTP. */
int tftp_server_run(const tftp_server_cfg_t *cfg); /* Prend la configuration du serveur. */

/*---------------------------------------------------------------------------------------------------------------------*/

/* Fonctions utilitaires générales. */
bool tftp_mode_is_supported(const char *mode); /* Vérifie si le mode de transfert demandé est supporté. */
                                               /* Pour les étapes 1 et 2, seul le mode "octet" est accepté. */
                                               /* Si le client envoie "netascii", le serveur devrait renvoyer une erreur. */

/* Fonction d'aide à la sécurité : vérifie que le nom de fichier est sûr. */
bool tftp_filename_is_safe(const char *filename); /* Refuse les chemins relatifs (ex: ".."), les chemins absolus, etc., pour éviter les failles de sécurité. */

/* ---------- ---------- ---------- ---------- ---------- */

/* Fonction pour obtenir le rwlock associé à un fichier (gestion multithreading) */
pthread_rwlock_t* tftp_get_file_lock(const char *filename);

/* Récupère la valeur d'une option spécifique dans un paquet OACK. */
const char* tftp_get_option_value(const tftp_packet_view_t *pv, const char *key);

/* Calcule le numéro de bloc suivant pour les transferts de fichiers de grande taille (RFC2347). */
uint16_t tftp_bigfile_next(uint16_t block); 

/* Calcule le numéro de bloc précédent attendu pour les transferts de fichiers de grande taille (RFC2347). */ 
uint16_t tftp_bigfile_prev_expected(uint16_t expected); 

/* Calcule le numéro de bloc suivant pour les transferts de fichiers standard (numérotation mod 65536). */
uint16_t tftp_std_next(uint16_t block); 

/* ---------- ---------- ---------- ---------- ---------- */

#endif