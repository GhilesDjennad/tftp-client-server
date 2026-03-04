#define _XOPEN_SOURCE 600
#define _POSIX_C_SOURCE 200809L

// Inclure la bibliothèque de manipulation de chaînes de caractères pour les fonctions comme strcasecmp, strstr, strchr.
#include <string.h>
#include <strings.h>
// Inclure la bibliothèque pour les types booléens (true, false).
#include <stdbool.h>
/* ---------- ---------- ---------- */
#include <stdint.h>
/* ---------- ---------- ---------- */
// Inclure le fichier d'en-tête pour les définitions du protocole TFTP.
#include "tftp.h"

// Fonction pour vérifier si le mode TFTP spécifié est supporté.
bool tftp_mode_is_supported(const char *mode)
{
    // Vérifie si le pointeur 'mode' est nul.
    if (!mode)
        // Si nul, le mode n'est pas supporté.
        return false;

    // Le mode TFTP est insensible à la casse.
    // Compare le mode spécifié avec "octet" de manière insensible à la casse.
    return (strcasecmp(mode, "octet") == 0);
}

// Fonction pour vérifier si un nom de fichier TFTP est sûr (sécurisé).
bool tftp_filename_is_safe(const char *filename)
{
    // Vérifie si le pointeur 'filename' est nul ou si le nom de fichier est vide.
    if (!filename || filename[0] == '\0')
        // Si nul ou vide, le nom de fichier n'est pas sûr.
        return false;

    // Refuser les chemins absolus.
    // Vérifie si le nom de fichier commence par un '/'.
    if (filename[0] == '/')
        // Si oui, ce n'est pas sûr.
        return false;

    // Refuser le "parent directory traversal" (tentative d'accès à des répertoires parents).
    // Vérifie si le nom de fichier contient "..".
    if (strstr(filename, ".."))
        // Si oui, ce n'est pas sûr.
        return false;

    // Refuser les barres obliques inversées (utilisées dans les chemins Windows).
    // Vérifie si le nom de fichier contient '\\'.
    if (strchr(filename, '\\'))
        // Si oui, ce n'est pas sûr.
        return false;

    // Si toutes les vérifications passent, le nom de fichier est considéré comme sûr.
    return true;
}

/* ---------- ---------- ----------*/

const char* tftp_get_option_value(const tftp_packet_view_t *pv, const char *key)
{
    if (!pv || !key) return NULL;

    for (size_t i = 0; i < pv->options_count; i++) {
        if (strcmp(pv->options[i].key, key) == 0) {
            return pv->options[i].val;
        }
    }
    return NULL;
}

/* bigfile helpers */

uint16_t tftp_bigfile_next(uint16_t block){
    if (block >= 65535) return 1;
    if (block == 0) return 1;
    return (uint16_t)(block + 1);
}

uint16_t tftp_bigfile_prev_expected(uint16_t expected){
    if (expected <= 1) return 65535;
    return (uint16_t)(expected - 1);
} 

uint16_t tftp_std_next(uint16_t block){
    return (uint16_t)(block + 1);
}

/* ---------- ---------- ---------- */
