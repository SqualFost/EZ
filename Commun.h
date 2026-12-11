#ifndef COMMUN_H
#define COMMUN_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>

/* Tailles de base des champs de messages (Enonce_ISY.pdf section 1.3) */
#define TAILLE_ORDRE 4
#define TAILLE_EMETTEUR 20
#define TAILLE_TEXTE 100
#define TAILLE_IP 64
#define TAILLE_CONF_PATH 256

/* Valeurs reseau par defaut */
#define DEFAULT_SERVER_IP "127.0.0.1"
#define DEFAULT_SERVER_PORT 8000
#define DEFAULT_MAX_GROUPE 10

/* Structure de base des messages echanges */
typedef struct {
    char Ordre[TAILLE_ORDRE];
    char Emetteur[TAILLE_EMETTEUR];
    char Texte[TAILLE_TEXTE];
} struct_message;

#endif /* COMMUN_H */
