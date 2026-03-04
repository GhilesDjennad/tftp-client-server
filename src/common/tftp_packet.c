#define _XOPEN_SOURCE 600
#define _POSIX_C_SOURCE 200809L

/**
 * @file tftp_packet.c
 * @brief Ce fichier contient les fonctions pour construire (packer) et analyser (unpacker) les paquets TFTP.
 *
 * Il fournit des fonctions pour créer chaque type de paquet TFTP (RRQ, WRQ, DATA, ACK, ERROR)
 * et une fonction pour analyser un paquet reçu dans une structure de vue unifiée.
 */

#include "tftp.h"      // Contient les définitions des structures et constantes TFTP
#include <string.h>    // Pour les fonctions de manipulation de chaînes (memcpy, strnlen)
#include <strings.h> 
#include <arpa/inet.h> // Pour htons (host to network short) et ntohs (network to host short)

/* ---------- Helpers (fonctions utilitaires internes) ---------- */

/**
 * @brief Écrit un entier non signé de 16 bits (uint16_t) dans un buffer à un décalage donné.
 *
 * @param buf Le buffer de destination.
 * @param buf_len La taille totale du buffer.
 * @param off Le décalage (en octets) où commencer à écrire.
 * @param v La valeur (uint16_t) à écrire.
 * @return 0 en cas de succès, -1 si le buffer est trop petit.
 */
static int write_u16(uint8_t *buf, size_t buf_len, size_t off, uint16_t v)
{
    // Vérifie si l'écriture de 2 octets dépassera la taille du buffer.
    if (off + 2 > buf_len) return -1;
    // Convertit la valeur de l'ordre des octets de l'hôte vers l'ordre réseau (Big Endian).
    uint16_t net = htons(v);
    // Copie les 2 octets de la valeur convertie dans le buffer à la position spécifiée.
    memcpy(buf + off, &net, 2);
    // Retourne 0 pour indiquer que l'opération a réussi.
    return 0;
}

/**
 * @brief Lit un entier non signé de 16 bits (uint16_t) depuis un buffer à un décalage donné.
 *
 * @param buf Le buffer source.
 * @param len La longueur des données dans le buffer.
 * @param off Le décalage (en octets) où commencer à lire.
 * @param out Pointeur pour stocker la valeur lue.
 * @return 0 en cas de succès, -1 si la lecture dépasse les limites du buffer.
 */
static int read_u16(const uint8_t *buf, size_t len, size_t off, uint16_t *out)
{
    // Vérifie si la lecture de 2 octets dépassera la longueur des données.
    if (off + 2 > len) return -1;
    // Variable temporaire pour stocker les octets lus.
    uint16_t net;
    // Copie 2 octets du buffer vers la variable temporaire.
    memcpy(&net, buf + off, 2);
    // Convertit la valeur de l'ordre des octets réseau vers l'ordre hôte et la stocke dans *out.
    *out = ntohs(net);
    // Retourne 0 pour indiquer que l'opération a réussi.
    return 0;
}

/* ---------- ---------- ---------- */
static int write_cstring(uint8_t *buf, size_t buf_len, size_t *off, const char *s, size_t max_len){
    if(!buf || !off || !s) return -1;

    size_t sl = strnlen(s, max_len);
    size_t need = sl + 1;
    if (*off + need > buf_len) return -1;

    memcpy(buf + *off, s, sl);
    *off += sl;
    buf[(*off)++] = 0;
    return 0;
}
/* ---------- ---------- ---------- */

/**
 * @brief Lit une chaîne de caractères terminée par un octet nul depuis un buffer.
 *
 * La lecture commence à un décalage donné, et le décalage est mis à jour après la lecture.
 *
 * @param buf Le buffer source.
 * @param len La longueur des données dans le buffer.
 * @param off Pointeur vers le décalage de lecture (mis à jour par la fonction).
 * @param dst Le buffer de destination pour la chaîne lue.
 * @param dst_cap La capacité du buffer de destination.
 * @return 0 en cas de succès, -1 en cas d'erreur (dépassement, pas de terminateur nul).
 */
static int read_cstring(const uint8_t *buf, size_t len, size_t *off,
                        char *dst, size_t dst_cap)
{
    // Vérifie si le décalage de départ est déjà en dehors du buffer.
    if (*off >= len) return -1;

    // Trouve la fin de la chaîne (le caractère nul).
    size_t i = *off;
    while (i < len && buf[i] != 0) i++;

    // Si on a atteint la fin du buffer sans trouver de '\0', c'est une erreur.
    if (i >= len) return -1;
    // Calcule la longueur de la chaîne (sans le '\0').
    size_t slen = i - *off;
    // Le buffer de destination doit avoir au moins la place pour le '\0'.
    if (dst_cap == 0) return -1;

    // Détermine combien d'octets copier (pour éviter le débordement de dst).
    size_t to_copy = (slen < (dst_cap - 1)) ? slen : (dst_cap - 1);
    // Copie la chaîne depuis le buffer source vers la destination.
    memcpy(dst, buf + *off, to_copy);
    // Ajoute le terminateur nul pour garantir une chaîne C valide.
    dst[to_copy] = '\0';

    // Met à jour le décalage pour pointer après le '\0' lu.
    *off = i + 1;
    // Retourne 0 pour indiquer le succès.
    return 0;
}

/**
 * @brief Vérifie si un opcode TFTP est valide (entre 1 et 5).
 *
 * @param op L'opcode à vérifier.
 * @return true si l'opcode est valide, false sinon.
 */
static bool opcode_valid(uint16_t op)
{
    // Un opcode TFTP doit être dans la plage [1, 6].
    // 6 AU LIEU DE 5 CAR LE RFC2347 INTRODUIT L'OPCODE 6 POUR LES OPTIONS.
    return op >= 1 && op <= 6;
}

/* ---------- Fonctions de construction (packing) de paquets ---------- */

/**
 * @brief Construit un paquet de demande de lecture (RRQ).
 *
 * Format : [Opcode=1 (2o)] [NomFichier (n o)] [0 (1o)] [Mode (n o)] [0 (1o)]
 *
 * @param buf Le buffer où construire le paquet.
 * @param buf_len La taille du buffer.
 * @param filename Le nom du fichier à demander.
 * @param mode Le mode de transfert ("netascii" ou "octet").
 * @return La taille du paquet construit en octets, ou -1 en cas d'erreur.
 */

/*
int tftp_build_rrq(uint8_t *buf, size_t buf_len,
                   const char *filename, const char *mode)
{
    // Vérification des pointeurs non nuls.
    if (!buf || !filename || !mode) return -1;

    // Calcule la longueur des chaînes pour s'assurer qu'elles ne dépassent pas les limites TFTP.
    size_t fn_len = strnlen(filename, TFTP_MAX_FILENAME);
    size_t mode_len = strnlen(mode, TFTP_MAX_MODE);

    // Calcule la taille totale nécessaire pour le paquet.
    size_t need = 2 + fn_len + 1 + mode_len + 1;
    // Vérifie si le buffer est assez grand.
    if (need > buf_len) return -1;

    // Écrit l'opcode RRQ (1) au début du buffer.
    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_RRQ) < 0) return -1;

    // Commence à écrire après l'opcode.
    size_t off = 2;
    // Copie le nom du fichier.
    memcpy(buf + off, filename, fn_len);
    off += fn_len;
    // Ajoute le terminateur nul après le nom du fichier.
    buf[off++] = 0;

    // Copie le mode de transfert.
    memcpy(buf + off, mode, mode_len);
    off += mode_len;
    // Ajoute le terminateur nul après le mode.
    buf[off++] = 0;

    // Retourne la taille totale du paquet.
    return (int)off;
}
*/

/* ---------- ---------- ---------- */
int tftp_build_rrq(uint8_t *buf, size_t buf_len,
                   const char *filename, const char *mode)
{
    return tftp_build_rrq_opts(buf, buf_len, filename, mode, NULL, 0);
}
/* ---------- ---------- ---------- */

/**
 * @brief Construit un paquet de demande d'écriture (WRQ).
 *
 * Format : [Opcode=2 (2o)] [NomFichier (n o)] [0 (1o)] [Mode (n o)] [0 (1o)]
 *
 * @param buf Le buffer où construire le paquet.
 * @param buf_len La taille du buffer.
 * @param filename Le nom du fichier à écrire.
 * @param mode Le mode de transfert ("netascii" ou "octet").
 * @return La taille du paquet construit en octets, ou -1 en cas d'erreur.
 */
/*
int tftp_build_wrq(uint8_t *buf, size_t buf_len,
                   const char *filename, const char *mode)
{
    // La logique est identique à RRQ, seul l'opcode change.
    if (!buf || !filename || !mode) return -1;

    size_t fn_len = strnlen(filename, TFTP_MAX_FILENAME);
    size_t mode_len = strnlen(mode, TFTP_MAX_MODE);

    size_t need = 2 + fn_len + 1 + mode_len + 1;
    if (need > buf_len) return -1;

    // Écrit l'opcode WRQ (2).
    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_WRQ) < 0) return -1;

    size_t off = 2;
    memcpy(buf + off, filename, fn_len);
    off += fn_len;
    buf[off++] = 0;

    memcpy(buf + off, mode, mode_len);
    off += mode_len;
    buf[off++] = 0;

    return (int)off;
}
*/

/* ---------- ---------- ---------- */
int tftp_build_wrq(uint8_t *buf, size_t buf_len,
                   const char *filename, const char *mode)
{
    return tftp_build_wrq_opts(buf, buf_len, filename, mode, NULL, 0);
}

int tftp_build_rrq_opts(uint8_t *buf, size_t buf_len, const char *filename, const char *mode, const tftp_option_kv_t *opts, size_t nopts){
    if (!buf || !filename || !mode) return -1;
    if (nopts > TFTP_MAX_OPTIONS) return -1;

    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_RRQ) < 0) return -1;

    size_t off = 2;
    if(write_cstring(buf, buf_len, &off, filename, TFTP_MAX_FILENAME) < 0) return -1;
    if(write_cstring(buf, buf_len, &off, mode, TFTP_MAX_MODE) < 0) return -1;

    for (size_t i = 0 ; i < nopts ; i++){
        if(write_cstring(buf, buf_len, &off, opts[i].key, TFTP_MAX_OPT_KEY) < 0) return -1;
        if(write_cstring(buf, buf_len, &off, opts[i].val, TFTP_MAX_OPT_VAL) < 0) return -1;
    }
    return (int)off;
}

int tftp_build_wrq_opts(uint8_t *buf, size_t buf_len, const char *filename, const char *mode, const tftp_option_kv_t *opts, size_t nopts){
    if (!buf || !filename || !mode) return -1;
    if (nopts > TFTP_MAX_OPTIONS) return -1;

    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_WRQ) < 0) return -1;

    size_t off = 2;
    if(write_cstring(buf, buf_len, &off, filename, TFTP_MAX_FILENAME) < 0) return -1;
    if(write_cstring(buf, buf_len, &off, mode, TFTP_MAX_MODE) < 0) return -1;

    for (size_t i = 0 ; i < nopts ; i++){
        if(write_cstring(buf, buf_len, &off, opts[i].key, TFTP_MAX_OPT_KEY) < 0) return -1;
        if(write_cstring(buf, buf_len, &off, opts[i].val, TFTP_MAX_OPT_VAL) < 0) return -1;
    }
    return (int)off;
}

int tftp_build_oack(uint8_t *buf, size_t buf_len, const tftp_option_kv_t *opts, size_t nopts){
    if (!buf) return -1;
    if (nopts > TFTP_MAX_OPTIONS) return -1;

    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_OACK) < 0) return -1;

    size_t off = 2;
    for (size_t i = 0 ; i < nopts ; i++){
        if(write_cstring(buf, buf_len, &off, opts[i].key, TFTP_MAX_OPT_KEY) < 0) return -1;
        if(write_cstring(buf, buf_len, &off, opts[i].val, TFTP_MAX_OPT_VAL) < 0) return -1;
    }
    return (int)off;
}
/* ---------- ---------- ---------- */

/**
 * @brief Construit un paquet de données (DATA).
 *
 * Format : [Opcode=3 (2o)] [NumBloc (2o)] [Données (0-512 o)]
 *
 * @param buf Le buffer où construire le paquet.
 * @param buf_len La taille du buffer.
 * @param block Le numéro du bloc de données.
 * @param data Le pointeur vers les données à envoyer.
 * @param data_len La longueur des données.
 * @return La taille du paquet construit en octets, ou -1 en cas d'erreur.
 */
int tftp_build_data(uint8_t *buf, size_t buf_len,
                    uint16_t block, const uint8_t *data, size_t data_len)
{
    // Vérification du buffer.
    if (!buf) return -1;
    // La taille des données ne doit pas dépasser la limite TFTP (512 octets).
    if (data_len > TFTP_BLOCK_SIZE) return -1;
    // Si des données sont spécifiées (data_len > 0), le pointeur de données doit être valide.
    if (data_len > 0 && !data) return -1;

    // Calcule la taille nécessaire : 4 octets d'en-tête + la taille des données.
    size_t need = 4 + data_len;
    if (need > buf_len) return -1;

    // Écrit l'opcode DATA (3).
    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_DATA) < 0) return -1;
    // Écrit le numéro du bloc.
    if (write_u16(buf, buf_len, 2, block) < 0) return -1;

    // S'il y a des données, les copie dans le paquet après l'en-tête.
    if (data_len > 0) memcpy(buf + 4, data, data_len);

    // Retourne la taille totale du paquet.
    return (int)need;
}

/**
 * @brief Construit un paquet d'acquittement (ACK).
 *
 * Format : [Opcode=4 (2o)] [NumBloc (2o)]
 *
 * @param buf Le buffer où construire le paquet.
 * @param buf_len La taille du buffer.
 * @param block Le numéro du bloc à acquitter.
 * @return La taille du paquet (4 octets), ou -1 en cas d'erreur.
 */
int tftp_build_ack(uint8_t *buf, size_t buf_len, uint16_t block)
{
    // Vérification du buffer.
    if (!buf) return -1;
    // Un paquet ACK a une taille fixe de 4 octets.
    if (buf_len < 4) return -1;

    // Écrit l'opcode ACK (4).
    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_ACK) < 0) return -1;
    // Écrit le numéro de bloc acquitté.
    if (write_u16(buf, buf_len, 2, block) < 0) return -1;

    // Retourne la taille fixe du paquet ACK.
    return 4;
}

/**
 * @brief Construit un paquet d'erreur (ERROR).
 *
 * Format : [Opcode=5 (2o)] [CodeErreur (2o)] [MsgErreur (n o)] [0 (1o)]
 *
 * @param buf Le buffer où construire le paquet.
 * @param buf_len La taille du buffer.
 * @param code Le code d'erreur TFTP.
 * @param msg Le message d'erreur explicatif.
 * @return La taille du paquet construit en octets, ou -1 en cas d'erreur.
 */
int tftp_build_error(uint8_t *buf, size_t buf_len,
                     tftp_errcode_t code, const char *msg)
{
    // Vérification des pointeurs.
    if (!buf || !msg) return -1;

    // Calcule la longueur du message d'erreur.
    size_t msg_len = strnlen(msg, TFTP_MAX_ERRMSG);

    // Calcule la taille nécessaire pour le paquet.
    size_t need = 4 + msg_len + 1;
    if (need > buf_len) return -1;

    // Écrit l'opcode ERROR (5).
    if (write_u16(buf, buf_len, 0, (uint16_t)TFTP_OP_ERROR) < 0) return -1;
    // Écrit le code d'erreur.
    if (write_u16(buf, buf_len, 2, (uint16_t)code) < 0) return -1;

    // Copie le message d'erreur.
    memcpy(buf + 4, msg, msg_len);
    // Ajoute le terminateur nul après le message.
    buf[4 + msg_len] = 0;

    // Retourne la taille totale du paquet.
    return (int)need;
}

/* ---------- ---------- ---------- */
static int parse_options(const uint8_t *buf, size_t len, size_t *off, tftp_packet_view_t *out){
    while(*off < len && out->options_count < TFTP_MAX_OPTIONS){
        char k[TFTP_MAX_OPT_KEY];
        char v[TFTP_MAX_OPT_VAL];

        if(read_cstring(buf, len, off, k, sizeof(k)) < 0) return -1;
        if(*off > len) return -1;
        if(*off == len) return -1;

        if(read_cstring(buf, len, off, v, sizeof(v)) < 0) return -1;

        strncpy(out->options[out->options_count].key, k, TFTP_MAX_OPT_KEY - 1);
        out->options[out->options_count].key[TFTP_MAX_OPT_KEY - 1] = '\0';
        strncpy(out->options[out->options_count].val, v, TFTP_MAX_OPT_VAL - 1);
        out->options[out->options_count].val[TFTP_MAX_OPT_VAL - 1] = '\0';

        out->options_count++;
    }
    return 0;
}
/* ---------- ---------- ---------- */

/* ---------- Fonction d'analyse (unpacking) de paquets ---------- */

/**
 * @brief Analyse un buffer reçu et remplit une structure de vue de paquet TFTP.
 *
 * Cette fonction détermine le type de paquet et extrait les informations pertinentes
 * (nom de fichier, mode, numéro de bloc, etc.) dans une structure unifiée.
 *
 * @param buf Le buffer contenant le paquet reçu.
 * @param len La longueur des données dans le buffer.
 * @param out Pointeur vers la structure tftp_packet_view_t à remplir.
 * @return 0 en cas de succès, -1 si le paquet est malformé ou invalide.
 */
int tftp_parse_packet(const uint8_t *buf, size_t len, tftp_packet_view_t *out)
{
    // Vérifie la validité des arguments et la longueur minimale (pour l'opcode).
    if (!buf || !out) return -1;
    if (len < 2) return -1;

    // Initialise la structure de sortie à zéro.
    memset(out, 0, sizeof(*out));
    out->data = NULL; // Le pointeur de données est nul par défaut.
    out->data_len = 0;
    /* ---------- ---------- ---------- */
    out->options_count = 0;
    /* ---------- ---------- ---------- */

    // Lit les deux premiers octets pour obtenir l'opcode.
    uint16_t op16 = 0;
    if (read_u16(buf, len, 0, &op16) < 0) return -1;
    // Vérifie si l'opcode est dans la plage valide [1-5].
    if (!opcode_valid(op16)) return -1;

    // Stocke l'opcode dans la structure de sortie.
    out->opcode = (tftp_opcode_t)op16;

    // Traite le paquet en fonction de son opcode.
    if (out->opcode == TFTP_OP_RRQ || out->opcode == TFTP_OP_WRQ) {
        // Paquet RRQ/WRQ : opcode, nom de fichier, mode.
        size_t off = 2; // Commence la lecture après l'opcode.
        // Lit la chaîne du nom de fichier.
        if (read_cstring(buf, len, &off, out->filename, sizeof(out->filename)) < 0) return -1;
        // Lit la chaîne du mode.
        if (read_cstring(buf, len, &off, out->mode, sizeof(out->mode)) < 0) return -1;

        /* ---------- ---------- ---------- */
        if (off < len){
            if(parse_options(buf, len, &off, out) < 0) return -1;
        }
        /* ---------- ---------- ---------- */
        return 0; // Succès.
    }

    if(out->opcode == TFTP_OP_OACK){
        size_t off = 2; // Commence la lecture après l'opcode.
        if(off < len){
            if(parse_options(buf, len, &off, out) < 0) return -1;
        }
        return 0; // Succès.
    }

    if (out->opcode == TFTP_OP_DATA) {
        // Paquet DATA : opcode, numéro de bloc, données.
        // Doit avoir au moins 4 octets (opcode + numéro de bloc).
        if (len < 4) return -1;
        // Lit le numéro de bloc.
        if (read_u16(buf, len, 2, &out->block) < 0) return -1;

        // Le pointeur de données pointe directement dans le buffer reçu.
        out->data = buf + 4;
        // La longueur des données est le reste du paquet.
        out->data_len = len - 4;

        // Vérifie que la taille des données ne dépasse pas la limite autorisée.
        if (out->data_len > TFTP_BLOCK_SIZE) {
            return -1;
        }
        return 0; // Succès.
    }

    if (out->opcode == TFTP_OP_ACK) {
        // Paquet ACK : opcode, numéro de bloc.
        // Doit avoir exactement 4 octets.
        if (len != 4) return -1;
        // Lit le numéro de bloc.
        if (read_u16(buf, len, 2, &out->block) < 0) return -1;
        return 0; // Succès.
    }

    if (out->opcode == TFTP_OP_ERROR) {
        // Paquet ERROR : opcode, code d'erreur, message d'erreur.
        // Doit avoir au moins 5 octets (en-tête + message nul).
        if (len < 5) return -1;
        // Variable pour le code d'erreur.
        uint16_t ec = 0;
        // Lit le code d'erreur.
        if (read_u16(buf, len, 2, &ec) < 0) return -1;
        out->errcode = (tftp_errcode_t)ec;

        // Commence la lecture du message d'erreur après l'en-tête.
        size_t off = 4;
        // Lit la chaîne du message d'erreur.
        if (read_cstring(buf, len, &off, out->errmsg, sizeof(out->errmsg)) < 0) return -1;
        return 0; // Succès.
    }

    // Ce point ne devrait pas être atteint si opcode_valid et le switch sont corrects.
    return -1;
}

