#ifndef COMMUN_H
#define COMMUN_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/sem.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <arpa/inet.h>
#include <netinet/in.h>

/* Attribut pour eviter les warnings -Wunused-function sur les helpers static */
#if defined(__GNUC__) || defined(__clang__)
#define ISY_UNUSED __attribute__((unused))
#else
#define ISY_UNUSED
#endif

/* Compatibilite macOS / Linux pour union semun */
#if defined(__linux__)
union semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
    struct seminfo *__buf;
};
#endif

/* ========================================================================= */
/* Constantes de dimensionnement                                             */
/* ========================================================================= */

#define MAX_ORDRE           4
#define MAX_NOM             20
#define MAX_MDP             32
#define MAX_GROUPE_NOM      32
#define MAX_TEXTE           100
#define MAX_IP              16

/* Alias historiques conformes a Enonce_ISY.pdf */
#define TAILLE_ORDRE        MAX_ORDRE
#define TAILLE_EMETTEUR     MAX_NOM
#define TAILLE_TEXTE        MAX_TEXTE
#define TAILLE_IP           MAX_IP
#define TAILLE_CONF_PATH    256
#define TAILLE_TERMINAL_CMD 256

/* Capacites IPC / SHM */
#define MAX_GROUPES_SRV     10
#define MAX_MEMBRES_GRP     20
#define MAX_BANNIS_GRP      20
#define MAX_CLIENTS_SRV     32
#define MAX_HISTORIQUE      20
#define MAX_ACTIONS_GRP     16
#define MAX_AFFICHAGES      16
#define SHM_EVENT_BUF       64

/* Valeurs reseau par defaut */
#define DEFAULT_SERVER_IP       "127.0.0.1"
#define DEFAULT_SERVER_PORT     8000
#define DEFAULT_BASE_GROUPE_PORT 8001
#define DEFAULT_MAX_GROUPE      10
#define DEFAULT_MAX_MEMBRES     20
#define DEFAULT_CLIENT_IP       "127.0.0.1"
#define DEFAULT_CLIENT_PORT     6001

/* ========================================================================= */
/* Ordres du protocole UDP et codes de retour                                */
/* ========================================================================= */

#define ORDRE_CON "CON" /* Connexion / authentification client -> serveur */
#define ORDRE_DEC "DEC" /* Deconnexion client -> serveur */
#define ORDRE_CRE "CRE" /* Creation d'un groupe */
#define ORDRE_SUP "SUP" /* Suppression d'un groupe (moderateur) */
#define ORDRE_LIS "LIS" /* Demande de liste des groupes */
#define ORDRE_REJ "REJ" /* Rejoindre un groupe */
#define ORDRE_QUI "QUI" /* Quitter un groupe */
#define ORDRE_MES "MES" /* Message de discussion sur un groupe */
#define ORDRE_CMD "CMD" /* Commande generique */
#define ORDRE_DEL "DEL" /* Exclusion d'un membre (Delete <membre>) */
#define ORDRE_LST "LST" /* Liste des membres d'un groupe (list) */
#define ORDRE_FUS "FUS" /* Fusionner deux groupes (Issue #12) */
#define ORDRE_STA "STA" /* Statistiques temps reel du groupe (Issue #13) */
#define ORDRE_PRV "PRV" /* Message prive @pseudo (Issue #13) */
#define ORDRE_ACK "ACK" /* Acquittement positif */
#define ORDRE_ERR "ERR" /* Acquittement negatif / erreur */
#define ORDRE_NOT "NOT" /* Notification d'action (exclusion, suppression, fusion) */
#define ORDRE_RED "RED" /* Redirection client vers groupe fusionne (Issue #12) */
#define ORDRE_HIS "HIS" /* Rejeu d'un message de l'historique (Issue #13) */

/* Codes de retour dans struct_message.iCodeRetour */
#define ISY_OK              0
#define ISY_ERR_INCONNU    -1
#define ISY_ERR_AUTH       -2
#define ISY_ERR_EXISTE     -3
#define ISY_ERR_INTROUVABLE -4
#define ISY_ERR_PLEIN      -5
#define ISY_ERR_BANNI      -6
#define ISY_ERR_DROITS     -7
#define ISY_ERR_MDP_GROUPE -8
#define ISY_ERR_DEJA_MEMBRE -9
#define ISY_ERR_FUSION     -10

/* ========================================================================= */
/* Structure des messages reseau (Enonce_ISY.pdf section 1.3 + extensions)   */
/* ========================================================================= */

typedef struct struct_message {
    char Ordre[MAX_ORDRE];            /* 3 caracteres + '\0' */
    char Emetteur[MAX_NOM];           /* Nom de l'utilisateur emetteur */
    char Texte[MAX_TEXTE];            /* Corps du message / detail */
    char Groupe[MAX_GROUPE_NOM];      /* Groupe cible (ou source pour FUS) */
    char Cible[MAX_GROUPE_NOM];       /* Membre cible (DEL/PRV) ou groupe dest (FUS) */
    char MotDePasse[MAX_MDP];         /* Mot de passe utilisateur ou groupe */
    char Ip[MAX_IP];                  /* Adresse IP associee */
    int  iPort;                       /* Port UDP associe */
    int  iMaxMembres;                 /* Capacite max du groupe */
    int  iCodeRetour;                 /* ISY_OK ou code erreur ISY_ERR_* */
    int  iNbParticipants;             /* Nombre de participants */
    int  iNbMessages;                 /* Nombre total de messages */
} struct_message;

/* ========================================================================= */
/* Architecture IPC cote Serveur : SHM_SRV + semaphores                      */
/* ========================================================================= */

/* Indices des semaphores dans l'ensemble sem_srv */
#define SEM_SRV_MUTEX       0
#define SEM_SRV_GRP_BASE    1
#define NB_SEM_SRV          (1 + MAX_GROUPES_SRV)

/* Types d'actions transmises de ServeurISY vers GroupeISY via SHM_SRV */
typedef enum {
    ACT_AUCUNE = 0,
    ACT_EXCLURE = 1,        /* Exclure cpCible par cpAuteur */
    ACT_FUSIONNER = 2,      /* Fusionner vers cpDestGroupe (iDestPort) */
    ACT_SUPPRIMER = 3,      /* Supprimer le groupe par cpAuteur */
    ACT_REJ_HISTORIQUE = 4  /* Envoyer l'historique au nouveau membre cpCible */
} TypeActionGroupe;

typedef struct {
    int  iActif;
    char cpNom[MAX_NOM];
    char cpMotDePasse[MAX_MDP];
    char cpIp[MAX_IP];
    int  iPort;
} ClientConnecte;

typedef struct {
    int  iActif;
    char cpNom[MAX_NOM];
    char cpIp[MAX_IP];
    int  iPort;
} MembreGroupe;

typedef struct {
    TypeActionGroupe eType;
    char cpAuteur[MAX_NOM];
    char cpCible[MAX_NOM];
    char cpDestGroupe[MAX_GROUPE_NOM];
    char cpIp[MAX_IP];
    int  iPort;
} ActionGroupe;

typedef struct {
    char   cpEmetteur[MAX_NOM];
    char   cpTexte[MAX_TEXTE];
    time_t tHorodatage;
    int    iEstAction; /* 0 = message normal, 1 = notification d'action */
} MessageHistorique;

typedef struct {
    int               iActif;
    pid_t             iPidGroupe;
    int               iPort;
    char              cpNom[MAX_GROUPE_NOM];
    char              cpModerateur[MAX_NOM];
    char              cpMotDePasse[MAX_MDP];
    int               iMaxMembres;
    int               iNbParticipants;
    int               iNbMessages;
    MembreGroupe      stMembres[MAX_MEMBRES_GRP];
    int               iNbBannis;
    char              cpBannis[MAX_BANNIS_GRP][MAX_NOM];
    int               iArretDemande;
    int               iNbActions;
    ActionGroupe      stActions[MAX_ACTIONS_GRP];
    int               iHistIndex;
    int               iHistCount;
    MessageHistorique stHistorique[MAX_HISTORIQUE];
} GroupeSHM;

typedef struct {
    int            iServeurArret;
    int            iMaxGroupes;
    int            iNbGroupesActifs;
    int            iNbClientsActifs;
    ClientConnecte stClients[MAX_CLIENTS_SRV];
    GroupeSHM      stGroupes[MAX_GROUPES_SRV];
} SHM_SRV;

/* ========================================================================= */
/* Architecture IPC cote Client : SHM_Client + semaphores                    */
/* ========================================================================= */

/* Sem 0 = mutex SHM_Client, Sem 1+slot = reveil dedie a chaque AffichageISY */
#define SEM_CLI_MUTEX       0
#define SEM_CLI_SLOT_BASE   1
#define NB_SEM_CLI          (1 + MAX_AFFICHAGES)

typedef struct {
    int           iActif;
    pid_t         iPidAffichage;
    char          cpGroupe[MAX_GROUPE_NOM];
    char          cpModerateur[MAX_NOM];
    int           iPortGroupe;
    unsigned long ulLastSeq;
    int           iFermerSlot;
} AffichageSlot;

typedef struct {
    unsigned long ulSeq;
    char          cpGroupe[MAX_GROUPE_NOM];
    char          cpOrdre[MAX_ORDRE];
    char          cpEmetteur[MAX_NOM];
    char          cpTexte[MAX_TEXTE];
    char          cpNouveauGroupe[MAX_GROUPE_NOM];
    char          cpNouveauMod[MAX_NOM];
    int           iNouveauPort;
} ClientEvent;

typedef struct {
    int           iClientArret;
    char          cpIpClient[MAX_IP];
    int           iPortClient;
    char          cpNomClient[MAX_NOM];
    unsigned long ulNextSeq;
    int           iWriteIdx;
    int           iCount;
    AffichageSlot stSlots[MAX_AFFICHAGES];
    ClientEvent   stEvents[SHM_EVENT_BUF];
} SHM_Client;

/* ========================================================================= */
/* Structures de configuration                                               */
/* ========================================================================= */

typedef struct {
    char cpServerIp[MAX_IP];
    int  iServerPort;
    int  iMaxGroupe;
    int  iMaxMembres;
    int  iBaseGroupePort;
} ConfigServeur;

typedef struct {
    char cpServerIp[MAX_IP];
    int  iServerPort;
    char cpClientIp[MAX_IP];
    int  iClientPort;
    char cpLogin[MAX_NOM];
    char cpPassword[MAX_MDP];
    char cpTerminal[TAILLE_TERMINAL_CMD];
} ConfigClient;

/* ========================================================================= */
/* Helpers communs (static pour inclusion propre dans les 4 binaires)        */
/* ========================================================================= */

/* Copie securisee avec garantie de caractere nul final */
static ISY_UNUSED void isy_copier_chaine(char *cpDest, const char *cpSrc, size_t szTaille)
{
    if (cpDest == NULL || szTaille == 0) {
        return;
    }
    if (cpSrc == NULL) {
        cpDest[0] = '\0';
        return;
    }
    strncpy(cpDest, cpSrc, szTaille - 1);
    cpDest[szTaille - 1] = '\0';
}

/* Supprime les espaces, tabulations et retours ligne en debut/fin de chaine */
static ISY_UNUSED void isy_trim(char *cpStr)
{
    size_t szLen;
    size_t szStart;

    if (cpStr == NULL) {
        return;
    }

    szStart = 0;
    while (cpStr[szStart] != '\0' && isspace((unsigned char)cpStr[szStart])) {
        szStart++;
    }
    if (szStart > 0) {
        memmove(cpStr, cpStr + szStart, strlen(cpStr + szStart) + 1);
    }

    szLen = strlen(cpStr);
    while (szLen > 0 && isspace((unsigned char)cpStr[szLen - 1])) {
        cpStr[szLen - 1] = '\0';
        szLen--;
    }
}

/* Installe un gestionnaire de signal via sigaction */
static ISY_UNUSED int isy_installer_signal(int iSig, void (*pHandler)(int), int iFlags)
{
    struct sigaction stAction;
    int iRet;

    memset(&stAction, 0, sizeof(stAction));
    stAction.sa_handler = pHandler;
    sigemptyset(&stAction.sa_mask);
    stAction.sa_flags = iFlags;

    iRet = sigaction(iSig, &stAction, NULL);
    if (iRet == -1) {
        perror("Erreur sigaction");
    }
    return iRet;
}

/* Initialise la valeur d'un semaphore via union semun (portable macOS/Linux) */
static ISY_UNUSED int isy_sem_setval(int iSemid, int iNum, int iVal)
{
    union semun stArg;
    int iRet;

    stArg.val = iVal;
    iRet = semctl(iSemid, iNum, SETVAL, stArg);
    if (iRet == -1) {
        perror("Erreur semctl SETVAL");
    }
    return iRet;
}

/* Operation P/V sur un semaphore avec reprise automatique sur EINTR */
static ISY_UNUSED int isy_sem_op(int iSemid, int iNum, short sOp)
{
    struct sembuf stBuf;
    int iRet;

    stBuf.sem_num = (unsigned short)iNum;
    stBuf.sem_op = sOp;
    stBuf.sem_flg = 0;

    do {
        iRet = semop(iSemid, &stBuf, 1);
    } while (iRet == -1 && errno == EINTR);

    return iRet;
}

/* Operation P (-1) sans reprise sur EINTR (permet l'arret sur signal) */
static ISY_UNUSED int isy_sem_p_intr(int iSemid, int iNum)
{
    struct sembuf stBuf;

    stBuf.sem_num = (unsigned short)iNum;
    stBuf.sem_op = -1;
    stBuf.sem_flg = 0;

    return semop(iSemid, &stBuf, 1);
}

static ISY_UNUSED int isy_sem_p(int iSemid, int iNum)
{
    return isy_sem_op(iSemid, iNum, -1);
}

static ISY_UNUSED int isy_sem_v(int iSemid, int iNum)
{
    return isy_sem_op(iSemid, iNum, 1);
}

/* Envoi UDP d'une structure struct_message avec gestion EINTR */
static ISY_UNUSED int isy_envoyer_udp(int iSock, const struct_message *pstMsg,
                                      const struct sockaddr_in *pstDest)
{
    ssize_t iEnvoyes;

    if (iSock < 0 || pstMsg == NULL || pstDest == NULL) {
        return -1;
    }

    do {
        iEnvoyes = sendto(iSock, pstMsg, sizeof(*pstMsg), 0,
                          (const struct sockaddr *)pstDest, sizeof(*pstDest));
    } while (iEnvoyes == -1 && errno == EINTR);

    if (iEnvoyes != (ssize_t)sizeof(*pstMsg)) {
        if (iEnvoyes == -1) {
            perror("Erreur sendto");
        }
        return -1;
    }
    return 0;
}

/* Reception UDP d'une structure struct_message */
static ISY_UNUSED ssize_t isy_recevoir_udp(int iSock, struct_message *pstMsg,
                                           struct sockaddr_in *pstSrc)
{
    socklen_t iLen;
    ssize_t iRecus;

    if (iSock < 0 || pstMsg == NULL || pstSrc == NULL) {
        return -1;
    }

    iLen = (socklen_t)sizeof(*pstSrc);
    memset(pstMsg, 0, sizeof(*pstMsg));
    iRecus = recvfrom(iSock, pstMsg, sizeof(*pstMsg), 0,
                      (struct sockaddr *)pstSrc, &iLen);
    return iRecus;
}

/* Parse une ligne CLE=VALEUR ; retourne 1 si valide, 0 sinon */
static ISY_UNUSED int isy_parser_ligne_conf(char *cpLigne, char *cpCle, size_t szCle,
                                            char *cpVal, size_t szVal)
{
    char *cpEgal;

    if (cpLigne == NULL) {
        return 0;
    }
    isy_trim(cpLigne);
    if (cpLigne[0] == '\0' || cpLigne[0] == '#') {
        return 0;
    }

    cpEgal = strchr(cpLigne, '=');
    if (cpEgal == NULL) {
        return 0;
    }

    *cpEgal = '\0';
    isy_copier_chaine(cpCle, cpLigne, szCle);
    isy_copier_chaine(cpVal, cpEgal + 1, szVal);
    isy_trim(cpCle);
    isy_trim(cpVal);
    return (cpCle[0] != '\0');
}

/* Lit le fichier de configuration serveur (serveur.conf) */
static ISY_UNUSED int isy_lire_conf_serveur(const char *cpChemin, ConfigServeur *pstConf)
{
    FILE *pFile;
    char cpLigne[256];
    char cpCle[64];
    char cpVal[192];

    if (cpChemin == NULL || pstConf == NULL) {
        return -1;
    }

    /* Valeurs par defaut */
    isy_copier_chaine(pstConf->cpServerIp, DEFAULT_SERVER_IP, sizeof(pstConf->cpServerIp));
    pstConf->iServerPort = DEFAULT_SERVER_PORT;
    pstConf->iMaxGroupe = DEFAULT_MAX_GROUPE;
    pstConf->iMaxMembres = DEFAULT_MAX_MEMBRES;
    pstConf->iBaseGroupePort = DEFAULT_BASE_GROUPE_PORT;

    pFile = fopen(cpChemin, "r");
    if (pFile == NULL) {
        perror("Erreur ouverture configuration serveur");
        return -1;
    }

    while (fgets(cpLigne, sizeof(cpLigne), pFile) != NULL) {
        if (!isy_parser_ligne_conf(cpLigne, cpCle, sizeof(cpCle), cpVal, sizeof(cpVal))) {
            continue;
        }
        if (strcmp(cpCle, "SERVER_IP") == 0 || strcmp(cpCle, "IP") == 0) {
            isy_copier_chaine(pstConf->cpServerIp, cpVal, sizeof(pstConf->cpServerIp));
        } else if (strcmp(cpCle, "SERVER_PORT") == 0 || strcmp(cpCle, "PORT") == 0) {
            pstConf->iServerPort = atoi(cpVal);
        } else if (strcmp(cpCle, "MAX_GROUPE") == 0) {
            pstConf->iMaxGroupe = atoi(cpVal);
            if (pstConf->iMaxGroupe <= 0 || pstConf->iMaxGroupe > MAX_GROUPES_SRV) {
                pstConf->iMaxGroupe = MAX_GROUPES_SRV;
            }
        } else if (strcmp(cpCle, "MAX_MEMBRES") == 0) {
            pstConf->iMaxMembres = atoi(cpVal);
            if (pstConf->iMaxMembres <= 0 || pstConf->iMaxMembres > MAX_MEMBRES_GRP) {
                pstConf->iMaxMembres = MAX_MEMBRES_GRP;
            }
        } else if (strcmp(cpCle, "BASE_GROUPE_PORT") == 0 ||
                   strcmp(cpCle, "PORT_BASE_GROUPE") == 0) {
            pstConf->iBaseGroupePort = atoi(cpVal);
        }
    }

    fclose(pFile);
    return 0;
}

/* Lit le fichier de configuration client (client.conf / client_*.conf) */
static ISY_UNUSED int isy_lire_conf_client(const char *cpChemin, ConfigClient *pstConf)
{
    FILE *pFile;
    char cpLigne[256];
    char cpCle[64];
    char cpVal[192];

    if (cpChemin == NULL || pstConf == NULL) {
        return -1;
    }

    /* Valeurs par defaut */
    isy_copier_chaine(pstConf->cpServerIp, DEFAULT_SERVER_IP, sizeof(pstConf->cpServerIp));
    pstConf->iServerPort = DEFAULT_SERVER_PORT;
    isy_copier_chaine(pstConf->cpClientIp, DEFAULT_CLIENT_IP, sizeof(pstConf->cpClientIp));
    pstConf->iClientPort = DEFAULT_CLIENT_PORT;
    isy_copier_chaine(pstConf->cpLogin, "Utilisateur", sizeof(pstConf->cpLogin));
    isy_copier_chaine(pstConf->cpPassword, "", sizeof(pstConf->cpPassword));
    isy_copier_chaine(pstConf->cpTerminal, "auto", sizeof(pstConf->cpTerminal));

    pFile = fopen(cpChemin, "r");
    if (pFile == NULL) {
        perror("Erreur ouverture configuration client");
        return -1;
    }

    while (fgets(cpLigne, sizeof(cpLigne), pFile) != NULL) {
        if (!isy_parser_ligne_conf(cpLigne, cpCle, sizeof(cpCle), cpVal, sizeof(cpVal))) {
            continue;
        }
        if (strcmp(cpCle, "SERVER_IP") == 0) {
            isy_copier_chaine(pstConf->cpServerIp, cpVal, sizeof(pstConf->cpServerIp));
        } else if (strcmp(cpCle, "SERVER_PORT") == 0) {
            pstConf->iServerPort = atoi(cpVal);
        } else if (strcmp(cpCle, "CLIENT_IP") == 0) {
            isy_copier_chaine(pstConf->cpClientIp, cpVal, sizeof(pstConf->cpClientIp));
        } else if (strcmp(cpCle, "CLIENT_PORT") == 0) {
            pstConf->iClientPort = atoi(cpVal);
        } else if (strcmp(cpCle, "LOGIN") == 0) {
            isy_copier_chaine(pstConf->cpLogin, cpVal, sizeof(pstConf->cpLogin));
        } else if (strcmp(cpCle, "PASSWORD") == 0) {
            isy_copier_chaine(pstConf->cpPassword, cpVal, sizeof(pstConf->cpPassword));
        } else if (strcmp(cpCle, "TERMINAL") == 0) {
            isy_copier_chaine(pstConf->cpTerminal, cpVal, sizeof(pstConf->cpTerminal));
        }
    }

    fclose(pFile);
    return 0;
}

#endif /* COMMUN_H */
