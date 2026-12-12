#include "../include/Commun.h"

static volatile sig_atomic_t g_iStop = 0;

/* Construit le chemin absolu de GroupeISY a partir du repertoire courant ou argv[0] */
static void serveurResoudreExeGroupe(const char *cpArgv0, char *cpDest, size_t szDest)
{
    char cpCwd[TAILLE_CONF_PATH];
    char cpDir[TAILLE_CONF_PATH];
    char *cpSlash;

    if (getcwd(cpCwd, sizeof(cpCwd)) == NULL) {
        isy_copier_chaine(cpDest, "./GroupeISY", szDest);
        return;
    }

    if (cpArgv0 != NULL && strchr(cpArgv0, '/') != NULL) {
        isy_copier_chaine(cpDir, cpArgv0, sizeof(cpDir));
        cpSlash = strrchr(cpDir, '/');
        if (cpSlash != NULL) {
            *cpSlash = '\0';
            if (cpDir[0] == '/') {
                snprintf(cpDest, szDest, "%s/GroupeISY", cpDir);
            } else if (cpDir[0] != '\0') {
                snprintf(cpDest, szDest, "%s/%s/GroupeISY", cpCwd, cpDir);
            } else {
                snprintf(cpDest, szDest, "/GroupeISY");
            }
            return;
        }
    }

    snprintf(cpDest, szDest, "%s/GroupeISY", cpCwd);
}

/* Gestionnaire de signal minimaliste (SIGINT / SIGTERM) */
static void gestionnaire_arret(int iSig)
{
    (void)iSig;
    g_iStop = 1;
}

/* Force la terminaison nulle des champs texte d'un message recu */
static void normaliser_message(struct_message *pstMsg)
{
    pstMsg->Ordre[MAX_ORDRE - 1] = '\0';
    pstMsg->Emetteur[MAX_NOM - 1] = '\0';
    pstMsg->Texte[MAX_TEXTE - 1] = '\0';
    pstMsg->Groupe[MAX_GROUPE_NOM - 1] = '\0';
    pstMsg->Cible[MAX_GROUPE_NOM - 1] = '\0';
    pstMsg->MotDePasse[MAX_MDP - 1] = '\0';
    pstMsg->Ip[MAX_IP - 1] = '\0';
}

/* Envoie une reponse d'erreur ORDRE_ERR au client */
static void envoyer_erreur(int iSock, const struct sockaddr_in *pstDest,
                           const char *cpEmetteur, int iCode, const char *cpTexte)
{
    struct_message stRep;

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ERR, sizeof(stRep.Ordre));
    if (cpEmetteur != NULL) {
        isy_copier_chaine(stRep.Emetteur, cpEmetteur, sizeof(stRep.Emetteur));
    }
    stRep.iCodeRetour = iCode;
    isy_copier_chaine(stRep.Texte, cpTexte, sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstDest);
}

/* Recherche un client authentifie par login */
static int trouver_client(const SHM_SRV *pstShm, const char *cpNom)
{
    int i;

    if (cpNom == NULL || cpNom[0] == '\0') {
        return -1;
    }
    for (i = 0; i < MAX_CLIENTS_SRV; i++) {
        if (pstShm->stClients[i].iActif &&
            strcmp(pstShm->stClients[i].cpNom, cpNom) == 0) {
            return i;
        }
    }
    return -1;
}

/* Recherche un groupe actif (non en cours d'arret) par nom */
static int trouver_groupe(const SHM_SRV *pstShm, const char *cpNom)
{
    int i;

    if (cpNom == NULL || cpNom[0] == '\0') {
        return -1;
    }
    for (i = 0; i < pstShm->iMaxGroupes; i++) {
        if (pstShm->stGroupes[i].iActif &&
            !pstShm->stGroupes[i].iArretDemande &&
            strcmp(pstShm->stGroupes[i].cpNom, cpNom) == 0) {
            return i;
        }
    }
    return -1;
}

/* Recherche un membre actif dans un groupe */
static int trouver_membre(const GroupeSHM *pstGrp, const char *cpNom)
{
    int i;

    if (cpNom == NULL || cpNom[0] == '\0') {
        return -1;
    }
    for (i = 0; i < MAX_MEMBRES_GRP; i++) {
        if (pstGrp->stMembres[i].iActif &&
            strcmp(pstGrp->stMembres[i].cpNom, cpNom) == 0) {
            return i;
        }
    }
    return -1;
}

/* Indique si un utilisateur figure dans la liste des bannis du groupe */
static int est_banni(const GroupeSHM *pstGrp, const char *cpNom)
{
    int i;

    if (cpNom == NULL || cpNom[0] == '\0') {
        return 0;
    }
    for (i = 0; i < pstGrp->iNbBannis && i < MAX_BANNIS_GRP; i++) {
        if (strcmp(pstGrp->cpBannis[i], cpNom) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Empile une action dans la file SHM du groupe ; retourne -1 si pleine */
static int pousser_action(GroupeSHM *pstGrp, const ActionGroupe *pstAct)
{
    if (pstGrp->iNbActions >= MAX_ACTIONS_GRP) {
        return -1;
    }
    pstGrp->stActions[pstGrp->iNbActions] = *pstAct;
    pstGrp->iNbActions++;
    return 0;
}

/* Recupere sans bloquer les processus GroupeISY termines et nettoie leurs slots */
static void collecter_fils_termines(int iSemid, SHM_SRV *pstShm)
{
    pid_t iPid;
    int iStatus;
    int i;

    while ((iPid = waitpid(-1, &iStatus, WNOHANG)) > 0) {
        if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
            continue;
        }
        for (i = 0; i < pstShm->iMaxGroupes; i++) {
            if (pstShm->stGroupes[i].iPidGroupe == iPid) {
                if (pstShm->stGroupes[i].iActif &&
                    !pstShm->stGroupes[i].iArretDemande &&
                    pstShm->iNbGroupesActifs > 0) {
                    pstShm->iNbGroupesActifs--;
                }
                memset(&pstShm->stGroupes[i], 0, sizeof(pstShm->stGroupes[i]));
                break;
            }
        }
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
    }
}

/* Cree et lie la socket UDP du serveur */
static int creer_socket_serveur(const ConfigServeur *pstConf)
{
    int iSock;
    int iOpt;
    struct sockaddr_in stAddrSrv;

    iSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (iSock == -1) {
        perror("Erreur socket ServeurISY");
        return -1;
    }

    iOpt = 1;
    if (setsockopt(iSock, SOL_SOCKET, SO_REUSEADDR, &iOpt, sizeof(iOpt)) == -1) {
        perror("Erreur setsockopt SO_REUSEADDR");
    }

    memset(&stAddrSrv, 0, sizeof(stAddrSrv));
    stAddrSrv.sin_family = AF_INET;
    stAddrSrv.sin_port = htons((uint16_t)pstConf->iServerPort);

    if (pstConf->cpServerIp[0] == '\0' ||
        strcmp(pstConf->cpServerIp, "0.0.0.0") == 0) {
        stAddrSrv.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        if (inet_pton(AF_INET, pstConf->cpServerIp, &stAddrSrv.sin_addr) <= 0) {
            fprintf(stderr, "Adresse IP serveur invalide : %s\n", pstConf->cpServerIp);
            close(iSock);
            return -1;
        }
    }

    if (bind(iSock, (struct sockaddr *)&stAddrSrv, sizeof(stAddrSrv)) == -1) {
        perror("Erreur bind ServeurISY");
        close(iSock);
        return -1;
    }

    return iSock;
}

/* Traite ORDRE_CON : authentification / enregistrement d'un client */
static void traiter_con(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr,
                        const char *cpSenderIp, int iSenderPort)
{
    struct_message stRep;
    char cpCliIp[MAX_IP];
    int iCliPort;
    int iIdx;
    int iFree;
    int i;

    if (pstMsg->Emetteur[0] == '\0') {
        envoyer_erreur(iSock, pstCliAddr, "", ISY_ERR_AUTH, "Login invalide");
        return;
    }

    isy_copier_chaine(cpCliIp,
                      (pstMsg->Ip[0] != '\0') ? pstMsg->Ip : cpSenderIp,
                      sizeof(cpCliIp));
    iCliPort = (pstMsg->iPort > 0) ? pstMsg->iPort : iSenderPort;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    iIdx = trouver_client(pstShm, pstMsg->Emetteur);
    if (iIdx >= 0) {
        if (strcmp(pstShm->stClients[iIdx].cpMotDePasse, pstMsg->MotDePasse) != 0) {
            isy_sem_v(iSemid, SEM_SRV_MUTEX);
            envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                           "Mot de passe incorrect pour cet utilisateur");
            return;
        }
        isy_copier_chaine(pstShm->stClients[iIdx].cpIp, cpCliIp,
                          sizeof(pstShm->stClients[iIdx].cpIp));
        pstShm->stClients[iIdx].iPort = iCliPort;
    } else {
        iFree = -1;
        for (i = 0; i < MAX_CLIENTS_SRV; i++) {
            if (!pstShm->stClients[i].iActif) {
                iFree = i;
                break;
            }
        }
        if (iFree < 0) {
            isy_sem_v(iSemid, SEM_SRV_MUTEX);
            envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                           "Nombre maximal de clients connectes atteint");
            return;
        }
        memset(&pstShm->stClients[iFree], 0, sizeof(pstShm->stClients[iFree]));
        pstShm->stClients[iFree].iActif = 1;
        isy_copier_chaine(pstShm->stClients[iFree].cpNom, pstMsg->Emetteur,
                          sizeof(pstShm->stClients[iFree].cpNom));
        isy_copier_chaine(pstShm->stClients[iFree].cpMotDePasse, pstMsg->MotDePasse,
                          sizeof(pstShm->stClients[iFree].cpMotDePasse));
        isy_copier_chaine(pstShm->stClients[iFree].cpIp, cpCliIp,
                          sizeof(pstShm->stClients[iFree].cpIp));
        pstShm->stClients[iFree].iPort = iCliPort;
        pstShm->iNbClientsActifs++;
    }

    isy_sem_v(iSemid, SEM_SRV_MUTEX);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Ip, cpCliIp, sizeof(stRep.Ip));
    stRep.iPort = iCliPort;
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Connexion acceptee", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_DEC : retire l'utilisateur de tous les groupes et de stClients */
static void traiter_dec(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    int iIdx;
    int iSlot;
    int iMem;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    for (iSlot = 0; iSlot < pstShm->iMaxGroupes; iSlot++) {
        if (!pstShm->stGroupes[iSlot].iActif) {
            continue;
        }
        iMem = trouver_membre(&pstShm->stGroupes[iSlot], pstMsg->Emetteur);
        if (iMem >= 0) {
            memset(&pstShm->stGroupes[iSlot].stMembres[iMem], 0,
                   sizeof(pstShm->stGroupes[iSlot].stMembres[iMem]));
            if (pstShm->stGroupes[iSlot].iNbParticipants > 0) {
                pstShm->stGroupes[iSlot].iNbParticipants--;
            }
        }
    }

    iIdx = trouver_client(pstShm, pstMsg->Emetteur);
    if (iIdx >= 0) {
        memset(&pstShm->stClients[iIdx], 0, sizeof(pstShm->stClients[iIdx]));
        if (pstShm->iNbClientsActifs > 0) {
            pstShm->iNbClientsActifs--;
        }
    }

    isy_sem_v(iSemid, SEM_SRV_MUTEX);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Deconnexion effectuee", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_LIS : renvoie la liste des groupes actifs */
static void traiter_lis(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    char cpLigne[64];
    const char *cpUser;
    size_t szUsed;
    int iNbActifs;
    int iLen;
    int i;

    cpUser = (pstMsg->Emetteur[0] != '\0') ? pstMsg->Emetteur : "Anonyme";
    printf("%s : Reception d une demande de listing des groupes de discussion\n", cpUser);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, cpUser, sizeof(stRep.Emetteur));
    stRep.iCodeRetour = ISY_OK;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, cpUser, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    szUsed = 0;
    iNbActifs = 0;
    if (pstShm->iNbGroupesActifs > 0) {
        for (i = 0; i < pstShm->iMaxGroupes; i++) {
            if (!pstShm->stGroupes[i].iActif || pstShm->stGroupes[i].iArretDemande) {
                continue;
            }
            iNbActifs++;
            iLen = snprintf(cpLigne, sizeof(cpLigne), "%s%s (%d/%d)",
                            (szUsed > 0) ? "\n" : "",
                            pstShm->stGroupes[i].cpNom,
                            pstShm->stGroupes[i].iNbParticipants,
                            pstShm->stGroupes[i].iMaxMembres);
            if (iLen > 0 && szUsed + (size_t)iLen < sizeof(stRep.Texte)) {
                memcpy(stRep.Texte + szUsed, cpLigne, (size_t)iLen);
                szUsed += (size_t)iLen;
                stRep.Texte[szUsed] = '\0';
            }
        }
    }
    stRep.iNbParticipants = iNbActifs;

    isy_sem_v(iSemid, SEM_SRV_MUTEX);

    printf("Envoi %s : liste des groupes de discussions\n", cpUser);
    fflush(stdout);
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_CRE : cree un groupe en SHM_SRV et lance GroupeISY */
static void traiter_cre(int iSock, int iShmid, int iSemid, SHM_SRV *pstShm,
                        const ConfigServeur *pstConf,
                        const char *cpExeGroupe,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    char szShmid[16];
    char szSemid[16];
    char szSlot[16];
    pid_t iPidFils;
    int iSlot;
    int iMaxMembres;
    int iPortGroupe;
    int i;

    printf("%s : Reception d une demande de creation de groupe %s\n",
           pstMsg->Emetteur, pstMsg->Groupe);
    fflush(stdout);

    collecter_fils_termines(iSemid, pstShm);

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    if (trouver_client(pstShm, pstMsg->Emetteur) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    if (pstMsg->Groupe[0] == '\0') {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Nom de groupe invalide");
        return;
    }

    if (trouver_groupe(pstShm, pstMsg->Groupe) >= 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_EXISTE,
                       "Ce nom de groupe existe deja");
        return;
    }

    if (pstShm->iNbGroupesActifs >= pstShm->iMaxGroupes) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "Nombre maximal de groupes atteint");
        return;
    }

    iSlot = -1;
    for (i = 0; i < pstShm->iMaxGroupes; i++) {
        if (!pstShm->stGroupes[i].iActif && pstShm->stGroupes[i].iPidGroupe == 0) {
            iSlot = i;
            break;
        }
    }
    if (iSlot < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "Aucun slot de groupe disponible");
        return;
    }

    iMaxMembres = pstMsg->iMaxMembres;
    if (iMaxMembres <= 0 || iMaxMembres > pstConf->iMaxMembres) {
        iMaxMembres = pstConf->iMaxMembres;
    }
    if (iMaxMembres > MAX_MEMBRES_GRP) {
        iMaxMembres = MAX_MEMBRES_GRP;
    }

    iPortGroupe = pstConf->iBaseGroupePort + iSlot;

    memset(&pstShm->stGroupes[iSlot], 0, sizeof(pstShm->stGroupes[iSlot]));
    pstShm->stGroupes[iSlot].iActif = 1;
    pstShm->stGroupes[iSlot].iPort = iPortGroupe;
    isy_copier_chaine(pstShm->stGroupes[iSlot].cpNom, pstMsg->Groupe,
                      sizeof(pstShm->stGroupes[iSlot].cpNom));
    isy_copier_chaine(pstShm->stGroupes[iSlot].cpModerateur, pstMsg->Emetteur,
                      sizeof(pstShm->stGroupes[iSlot].cpModerateur));
    isy_copier_chaine(pstShm->stGroupes[iSlot].cpMotDePasse, pstMsg->MotDePasse,
                      sizeof(pstShm->stGroupes[iSlot].cpMotDePasse));
    pstShm->stGroupes[iSlot].iMaxMembres = iMaxMembres;
    pstShm->iNbGroupesActifs++;

    if (isy_sem_setval(iSemid, SEM_SRV_GRP_BASE + iSlot, 0) == -1) {
        memset(&pstShm->stGroupes[iSlot], 0, sizeof(pstShm->stGroupes[iSlot]));
        if (pstShm->iNbGroupesActifs > 0) {
            pstShm->iNbGroupesActifs--;
        }
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur initialisation semaphore groupe");
        return;
    }

    snprintf(szShmid, sizeof(szShmid), "%d", iShmid);
    snprintf(szSemid, sizeof(szSemid), "%d", iSemid);
    snprintf(szSlot, sizeof(szSlot), "%d", iSlot);

    fflush(stdout);
    iPidFils = fork();
    switch (iPidFils) {
    case -1:
        perror("Erreur fork GroupeISY");
        memset(&pstShm->stGroupes[iSlot], 0, sizeof(pstShm->stGroupes[iSlot]));
        if (pstShm->iNbGroupesActifs > 0) {
            pstShm->iNbGroupesActifs--;
        }
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur creation du processus groupe");
        return;

    case 0:
        close(iSock);
        execl(cpExeGroupe, "GroupeISY", szShmid, szSemid, szSlot, (char *)NULL);
        perror("Erreur execl GroupeISY");
        _exit(127);

    default:
        pstShm->stGroupes[iSlot].iPidGroupe = iPidFils;
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        break;
    }

    printf("Groupe %s cree\n", pstMsg->Groupe);
    fflush(stdout);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    stRep.iPort = iPortGroupe;
    stRep.iMaxMembres = iMaxMembres;
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Groupe cree", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_REJ : verifie acces/banni/mdp/capacite et inscrit le membre */
static void traiter_rej(int iSock, int iSemid, SHM_SRV *pstShm,
                        const ConfigServeur *pstConf,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr,
                        const char *cpSenderIp, int iSenderPort)
{
    struct_message stRep;
    ActionGroupe stAct;
    char cpMemIp[MAX_IP];
    char cpMod[MAX_NOM];
    int iMemPort;
    int iCliIdx;
    int iSlot;
    int iFreeMem;
    int iGrpPort;
    int iMaxM;
    int iNbP;
    int i;

    printf("%s : Reception d une demande de connexion au groupe de discussion %s\n",
           pstMsg->Emetteur, pstMsg->Groupe);
    fflush(stdout);

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    iCliIdx = trouver_client(pstShm, pstMsg->Emetteur);
    if (iCliIdx < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    iSlot = trouver_groupe(pstShm, pstMsg->Groupe);
    if (iSlot < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Groupe introuvable");
        return;
    }

    if (est_banni(&pstShm->stGroupes[iSlot], pstMsg->Emetteur)) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_BANNI,
                       "Vous etes banni de ce groupe");
        return;
    }

    if (pstShm->stGroupes[iSlot].cpMotDePasse[0] != '\0' &&
        strcmp(pstShm->stGroupes[iSlot].cpMotDePasse, pstMsg->MotDePasse) != 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_MDP_GROUPE,
                       "Mot de passe du groupe incorrect");
        return;
    }

    if (trouver_membre(&pstShm->stGroupes[iSlot], pstMsg->Emetteur) >= 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_DEJA_MEMBRE,
                       "Deja membre du groupe");
        return;
    }

    if (pstShm->stGroupes[iSlot].iNbParticipants >= pstShm->stGroupes[iSlot].iMaxMembres) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "Groupe complet");
        return;
    }

    iFreeMem = -1;
    for (i = 0; i < MAX_MEMBRES_GRP; i++) {
        if (!pstShm->stGroupes[iSlot].stMembres[i].iActif) {
            iFreeMem = i;
            break;
        }
    }
    if (iFreeMem < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "Groupe complet");
        return;
    }

    if (pstMsg->Ip[0] != '\0') {
        isy_copier_chaine(cpMemIp, pstMsg->Ip, sizeof(cpMemIp));
    } else if (pstShm->stClients[iCliIdx].cpIp[0] != '\0') {
        isy_copier_chaine(cpMemIp, pstShm->stClients[iCliIdx].cpIp, sizeof(cpMemIp));
    } else {
        isy_copier_chaine(cpMemIp, cpSenderIp, sizeof(cpMemIp));
    }

    if (pstMsg->iPort > 0) {
        iMemPort = pstMsg->iPort;
    } else if (pstShm->stClients[iCliIdx].iPort > 0) {
        iMemPort = pstShm->stClients[iCliIdx].iPort;
    } else {
        iMemPort = iSenderPort;
    }

    memset(&pstShm->stGroupes[iSlot].stMembres[iFreeMem], 0,
           sizeof(pstShm->stGroupes[iSlot].stMembres[iFreeMem]));
    pstShm->stGroupes[iSlot].stMembres[iFreeMem].iActif = 1;
    isy_copier_chaine(pstShm->stGroupes[iSlot].stMembres[iFreeMem].cpNom,
                      pstMsg->Emetteur,
                      sizeof(pstShm->stGroupes[iSlot].stMembres[iFreeMem].cpNom));
    isy_copier_chaine(pstShm->stGroupes[iSlot].stMembres[iFreeMem].cpIp,
                      cpMemIp,
                      sizeof(pstShm->stGroupes[iSlot].stMembres[iFreeMem].cpIp));
    pstShm->stGroupes[iSlot].stMembres[iFreeMem].iPort = iMemPort;
    pstShm->stGroupes[iSlot].iNbParticipants++;

    memset(&stAct, 0, sizeof(stAct));
    stAct.eType = ACT_REJ_HISTORIQUE;
    isy_copier_chaine(stAct.cpAuteur, pstMsg->Emetteur, sizeof(stAct.cpAuteur));
    isy_copier_chaine(stAct.cpCible, pstMsg->Emetteur, sizeof(stAct.cpCible));
    isy_copier_chaine(stAct.cpIp, cpMemIp, sizeof(stAct.cpIp));
    stAct.iPort = iMemPort;
    (void)pousser_action(&pstShm->stGroupes[iSlot], &stAct);

    iGrpPort = pstShm->stGroupes[iSlot].iPort;
    iMaxM = pstShm->stGroupes[iSlot].iMaxMembres;
    iNbP = pstShm->stGroupes[iSlot].iNbParticipants;
    isy_copier_chaine(cpMod, pstShm->stGroupes[iSlot].cpModerateur, sizeof(cpMod));

    isy_sem_v(iSemid, SEM_SRV_MUTEX);
    isy_sem_v(iSemid, SEM_SRV_GRP_BASE + iSlot);

    printf("Envoi %s : Informations de connexion au groupe\n", pstMsg->Emetteur);
    fflush(stdout);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    isy_copier_chaine(stRep.Cible, cpMod, sizeof(stRep.Cible));
    if (pstConf->cpServerIp[0] != '\0' &&
        strcmp(pstConf->cpServerIp, "0.0.0.0") != 0) {
        isy_copier_chaine(stRep.Ip, pstConf->cpServerIp, sizeof(stRep.Ip));
    } else {
        isy_copier_chaine(stRep.Ip, DEFAULT_SERVER_IP, sizeof(stRep.Ip));
    }
    stRep.iPort = iGrpPort;
    stRep.iMaxMembres = iMaxM;
    stRep.iNbParticipants = iNbP;
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Connexion au groupe autorisee", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_QUI : retire le membre du groupe */
static void traiter_qui(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    int iSlot;
    int iMem;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    if (trouver_client(pstShm, pstMsg->Emetteur) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    iSlot = trouver_groupe(pstShm, pstMsg->Groupe);
    if (iSlot < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Groupe introuvable");
        return;
    }

    iMem = trouver_membre(&pstShm->stGroupes[iSlot], pstMsg->Emetteur);
    if (iMem < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Vous n'etes pas membre de ce groupe");
        return;
    }

    memset(&pstShm->stGroupes[iSlot].stMembres[iMem], 0,
           sizeof(pstShm->stGroupes[iSlot].stMembres[iMem]));
    if (pstShm->stGroupes[iSlot].iNbParticipants > 0) {
        pstShm->stGroupes[iSlot].iNbParticipants--;
    }

    isy_sem_v(iSemid, SEM_SRV_MUTEX);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Groupe quitte", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_DEL : exclusion et bannissement d'un membre par le moderateur */
static void traiter_del(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    ActionGroupe stAct;
    int iSlot;

    printf("%s : Reception d une demande d exclusion de %s\n",
           pstMsg->Emetteur, pstMsg->Cible);
    fflush(stdout);

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    if (trouver_client(pstShm, pstMsg->Emetteur) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    iSlot = trouver_groupe(pstShm, pstMsg->Groupe);
    if (iSlot < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Groupe introuvable");
        return;
    }

    if (strcmp(pstShm->stGroupes[iSlot].cpModerateur, pstMsg->Emetteur) != 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_DROITS,
                       "Action reservee au moderateur du groupe");
        return;
    }

    if (strcmp(pstMsg->Cible, pstMsg->Emetteur) == 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_DROITS,
                       "Le moderateur ne peut pas s'exclure lui-meme");
        return;
    }

    if (trouver_membre(&pstShm->stGroupes[iSlot], pstMsg->Cible) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Membre cible introuvable dans le groupe");
        return;
    }

    if (!est_banni(&pstShm->stGroupes[iSlot], pstMsg->Cible) &&
        pstShm->stGroupes[iSlot].iNbBannis < MAX_BANNIS_GRP) {
        isy_copier_chaine(
            pstShm->stGroupes[iSlot].cpBannis[pstShm->stGroupes[iSlot].iNbBannis],
            pstMsg->Cible,
            sizeof(pstShm->stGroupes[iSlot].cpBannis[0]));
        pstShm->stGroupes[iSlot].iNbBannis++;
    }

    memset(&stAct, 0, sizeof(stAct));
    stAct.eType = ACT_EXCLURE;
    isy_copier_chaine(stAct.cpAuteur, pstMsg->Emetteur, sizeof(stAct.cpAuteur));
    isy_copier_chaine(stAct.cpCible, pstMsg->Cible, sizeof(stAct.cpCible));

    if (pousser_action(&pstShm->stGroupes[iSlot], &stAct) == -1) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "File d'actions du groupe saturee");
        return;
    }

    isy_sem_v(iSemid, SEM_SRV_MUTEX);
    isy_sem_v(iSemid, SEM_SRV_GRP_BASE + iSlot);

    printf("%s exclu du groupe %s\n", pstMsg->Cible, pstMsg->Groupe);
    fflush(stdout);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    isy_copier_chaine(stRep.Cible, pstMsg->Cible, sizeof(stRep.Cible));
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Membre exclu", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_SUP : suppression d'un groupe par son moderateur */
static void traiter_sup(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    ActionGroupe stAct;
    pid_t iPidGrp;
    int iSlot;
    int iStatus;
    pid_t iRet;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    if (trouver_client(pstShm, pstMsg->Emetteur) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    iSlot = trouver_groupe(pstShm, pstMsg->Groupe);
    if (iSlot < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Groupe introuvable");
        return;
    }

    if (strcmp(pstShm->stGroupes[iSlot].cpModerateur, pstMsg->Emetteur) != 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_DROITS,
                       "Action reservee au moderateur du groupe");
        return;
    }

    memset(&stAct, 0, sizeof(stAct));
    stAct.eType = ACT_SUPPRIMER;
    isy_copier_chaine(stAct.cpAuteur, pstMsg->Emetteur, sizeof(stAct.cpAuteur));
    (void)pousser_action(&pstShm->stGroupes[iSlot], &stAct);

    pstShm->stGroupes[iSlot].iArretDemande = 1;
    iPidGrp = pstShm->stGroupes[iSlot].iPidGroupe;

    isy_sem_v(iSemid, SEM_SRV_MUTEX);
    isy_sem_v(iSemid, SEM_SRV_GRP_BASE + iSlot);

    if (iPidGrp > 0) {
        do {
            iRet = waitpid(iPidGrp, &iStatus, 0);
        } while (iRet == -1 && errno == EINTR && !g_iStop);
    }

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) != -1) {
        memset(&pstShm->stGroupes[iSlot], 0, sizeof(pstShm->stGroupes[iSlot]));
        if (pstShm->iNbGroupesActifs > 0) {
            pstShm->iNbGroupesActifs--;
        }
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
    }

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    stRep.iCodeRetour = ISY_OK;
    isy_copier_chaine(stRep.Texte, "Groupe supprime", sizeof(stRep.Texte));
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Traite ORDRE_FUS (Issue #12) : fusionne groupe source vers groupe destination */
static void traiter_fus(int iSock, int iSemid, SHM_SRV *pstShm,
                        const struct_message *pstMsg,
                        const struct sockaddr_in *pstCliAddr)
{
    struct_message stRep;
    ActionGroupe stAct;
    char cpDstMod[MAX_NOM];
    int iSrc;
    int iDst;
    int iNouveaux;
    int iDstPort;
    int i;
    int j;

    if (pstMsg->Groupe[0] == '\0' || pstMsg->Cible[0] == '\0') {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_FUSION,
                       "Groupes source et destination requis");
        return;
    }

    if (strcmp(pstMsg->Groupe, pstMsg->Cible) == 0) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_FUSION,
                       "Impossible de fusionner un groupe avec lui-meme");
        return;
    }

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INCONNU,
                       "Erreur semaphore serveur");
        return;
    }

    if (trouver_client(pstShm, pstMsg->Emetteur) < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_AUTH,
                       "Utilisateur non authentifie");
        return;
    }

    iSrc = trouver_groupe(pstShm, pstMsg->Groupe);
    iDst = trouver_groupe(pstShm, pstMsg->Cible);
    if (iSrc < 0 || iDst < 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_INTROUVABLE,
                       "Groupe source ou destination introuvable");
        return;
    }

    if (strcmp(pstShm->stGroupes[iSrc].cpModerateur, pstMsg->Emetteur) != 0 ||
        strcmp(pstShm->stGroupes[iDst].cpModerateur, pstMsg->Emetteur) != 0) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_DROITS,
                       "Vous devez etre moderateur des deux groupes");
        return;
    }

    iNouveaux = 0;
    for (i = 0; i < MAX_MEMBRES_GRP; i++) {
        if (!pstShm->stGroupes[iSrc].stMembres[i].iActif) {
            continue;
        }
        if (est_banni(&pstShm->stGroupes[iDst],
                      pstShm->stGroupes[iSrc].stMembres[i].cpNom)) {
            continue;
        }
        if (trouver_membre(&pstShm->stGroupes[iDst],
                           pstShm->stGroupes[iSrc].stMembres[i].cpNom) >= 0) {
            continue;
        }
        iNouveaux++;
    }

    if (pstShm->stGroupes[iDst].iNbParticipants + iNouveaux >
            pstShm->stGroupes[iDst].iMaxMembres ||
        pstShm->stGroupes[iDst].iNbParticipants + iNouveaux > MAX_MEMBRES_GRP) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_FUSION,
                       "Capacite du groupe destination insuffisante");
        return;
    }

    for (i = 0; i < MAX_MEMBRES_GRP; i++) {
        if (!pstShm->stGroupes[iSrc].stMembres[i].iActif) {
            continue;
        }
        if (est_banni(&pstShm->stGroupes[iDst],
                      pstShm->stGroupes[iSrc].stMembres[i].cpNom)) {
            continue;
        }
        if (trouver_membre(&pstShm->stGroupes[iDst],
                           pstShm->stGroupes[iSrc].stMembres[i].cpNom) >= 0) {
            continue;
        }
        for (j = 0; j < MAX_MEMBRES_GRP; j++) {
            if (!pstShm->stGroupes[iDst].stMembres[j].iActif) {
                pstShm->stGroupes[iDst].stMembres[j] =
                    pstShm->stGroupes[iSrc].stMembres[i];
                pstShm->stGroupes[iDst].iNbParticipants++;
                break;
            }
        }
    }

    memset(&stAct, 0, sizeof(stAct));
    stAct.eType = ACT_FUSIONNER;
    isy_copier_chaine(stAct.cpAuteur, pstMsg->Emetteur, sizeof(stAct.cpAuteur));
    isy_copier_chaine(stAct.cpDestGroupe, pstShm->stGroupes[iDst].cpNom,
                      sizeof(stAct.cpDestGroupe));
    isy_copier_chaine(stAct.cpCible, pstShm->stGroupes[iDst].cpModerateur,
                      sizeof(stAct.cpCible));
    stAct.iPort = pstShm->stGroupes[iDst].iPort;

    if (pousser_action(&pstShm->stGroupes[iSrc], &stAct) == -1) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstCliAddr, pstMsg->Emetteur, ISY_ERR_PLEIN,
                       "File d'actions du groupe source saturee");
        return;
    }

    pstShm->stGroupes[iSrc].iArretDemande = 1;
    if (pstShm->iNbGroupesActifs > 0) {
        pstShm->iNbGroupesActifs--;
    }

    iDstPort = pstShm->stGroupes[iDst].iPort;
    isy_copier_chaine(cpDstMod, pstShm->stGroupes[iDst].cpModerateur,
                      sizeof(cpDstMod));

    isy_sem_v(iSemid, SEM_SRV_MUTEX);
    isy_sem_v(iSemid, SEM_SRV_GRP_BASE + iSrc);

    memset(&stRep, 0, sizeof(stRep));
    isy_copier_chaine(stRep.Ordre, ORDRE_ACK, sizeof(stRep.Ordre));
    isy_copier_chaine(stRep.Emetteur, pstMsg->Emetteur, sizeof(stRep.Emetteur));
    isy_copier_chaine(stRep.Groupe, pstMsg->Groupe, sizeof(stRep.Groupe));
    isy_copier_chaine(stRep.Cible, pstMsg->Cible, sizeof(stRep.Cible));
    stRep.iPort = iDstPort;
    stRep.iCodeRetour = ISY_OK;
    snprintf(stRep.Texte, sizeof(stRep.Texte),
             "Fusion vers %s (mod: %s)", pstMsg->Cible, cpDstMod);
    isy_envoyer_udp(iSock, &stRep, pstCliAddr);
}

/* Arret propre sur signal : stoppe tous les GroupeISY, attend leur fin, libere IPC */
static void arreter_serveur(int iSock, int iShmid, int iSemid, SHM_SRV *pstShm)
{
    pid_t iPids[MAX_GROUPES_SRV];
    int iNbPids;
    int iStatus;
    int iEssais;
    pid_t iRet;
    int i;

    printf("\nArret propre de ServeurISY\n");
    fflush(stdout);

    iNbPids = 0;
    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) != -1) {
        pstShm->iServeurArret = 1;
        for (i = 0; i < pstShm->iMaxGroupes; i++) {
            if (pstShm->stGroupes[i].iPidGroupe > 0) {
                iPids[iNbPids++] = pstShm->stGroupes[i].iPidGroupe;
            }
        }
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
    } else {
        pstShm->iServeurArret = 1;
        for (i = 0; i < pstShm->iMaxGroupes; i++) {
            if (pstShm->stGroupes[i].iPidGroupe > 0) {
                iPids[iNbPids++] = pstShm->stGroupes[i].iPidGroupe;
            }
        }
    }

    for (i = 0; i < pstShm->iMaxGroupes; i++) {
        (void)isy_sem_v(iSemid, SEM_SRV_GRP_BASE + i);
    }

    for (i = 0; i < iNbPids; i++) {
        iEssais = 0;
        while (iEssais < 100) {
            iRet = waitpid(iPids[i], &iStatus, WNOHANG);
            if (iRet == iPids[i] || (iRet == -1 && errno == ECHILD)) {
                break;
            }
            usleep(20000);
            iEssais++;
        }
        if (iEssais >= 100) {
            if (kill(iPids[i], SIGTERM) == -1 && errno != ESRCH) {
                perror("Erreur kill SIGTERM GroupeISY");
            }
            do {
                iRet = waitpid(iPids[i], &iStatus, 0);
            } while (iRet == -1 && errno == EINTR);
        }
    }

    if (close(iSock) == -1) {
        perror("Erreur close socket ServeurISY");
    }
    if (shmdt(pstShm) == -1) {
        perror("Erreur shmdt SHM_SRV");
    }
    if (shmctl(iShmid, IPC_RMID, NULL) == -1) {
        perror("Erreur shmctl IPC_RMID SHM_SRV");
    }
    if (semctl(iSemid, 0, IPC_RMID) == -1) {
        perror("Erreur semctl IPC_RMID sem_srv");
    }
}

int main(int argc, char **argv)
{
    const char *cpFichierConf;
    char cpExeGroupe[TAILLE_CONF_PATH];
    ConfigServeur stConf;
    int iSock;
    int iShmid;
    int iSemid;
    SHM_SRV *pstShm;
    struct_message stMsg;
    struct sockaddr_in stCliAddr;
    char cpSenderIp[MAX_IP];
    int iSenderPort;
    ssize_t iRecus;
    int i;

    cpFichierConf = "config/serveur.conf";
    if (argc > 1) {
        cpFichierConf = argv[1];
    } else if (access(cpFichierConf, F_OK) != 0 && access("serveur.conf", F_OK) == 0) {
        cpFichierConf = "serveur.conf";
    }

    serveurResoudreExeGroupe(argv[0], cpExeGroupe, sizeof(cpExeGroupe));

    if (isy_lire_conf_serveur(cpFichierConf, &stConf) == -1) {
        exit(1);
    }
    printf("Lecture du fichier de configuration OK\n");
    fflush(stdout);

    iSock = creer_socket_serveur(&stConf);
    if (iSock == -1) {
        exit(1);
    }

    iShmid = shmget(IPC_PRIVATE, sizeof(SHM_SRV), IPC_CREAT | 0600);
    if (iShmid == -1) {
        perror("Erreur shmget SHM_SRV");
        close(iSock);
        exit(1);
    }

    pstShm = (SHM_SRV *)shmat(iShmid, NULL, 0);
    if (pstShm == (void *)-1) {
        perror("Erreur shmat SHM_SRV");
        if (shmctl(iShmid, IPC_RMID, NULL) == -1) {
            perror("Erreur shmctl IPC_RMID");
        }
        close(iSock);
        exit(1);
    }

    memset(pstShm, 0, sizeof(*pstShm));
    pstShm->iMaxGroupes = stConf.iMaxGroupe;
    pstShm->iNbGroupesActifs = 0;
    pstShm->iNbClientsActifs = 0;
    pstShm->iServeurArret = 0;

    iSemid = semget(IPC_PRIVATE, NB_SEM_SRV, IPC_CREAT | 0600);
    if (iSemid == -1) {
        perror("Erreur semget sem_srv");
        shmdt(pstShm);
        shmctl(iShmid, IPC_RMID, NULL);
        close(iSock);
        exit(1);
    }

    if (isy_sem_setval(iSemid, SEM_SRV_MUTEX, 1) == -1) {
        semctl(iSemid, 0, IPC_RMID);
        shmdt(pstShm);
        shmctl(iShmid, IPC_RMID, NULL);
        close(iSock);
        exit(1);
    }
    for (i = 0; i < MAX_GROUPES_SRV; i++) {
        if (isy_sem_setval(iSemid, SEM_SRV_GRP_BASE + i, 0) == -1) {
            semctl(iSemid, 0, IPC_RMID);
            shmdt(pstShm);
            shmctl(iShmid, IPC_RMID, NULL);
            close(iSock);
            exit(1);
        }
    }

    if (isy_installer_signal(SIGINT, gestionnaire_arret, 0) == -1 ||
        isy_installer_signal(SIGTERM, gestionnaire_arret, 0) == -1) {
        semctl(iSemid, 0, IPC_RMID);
        shmdt(pstShm);
        shmctl(iShmid, IPC_RMID, NULL);
        close(iSock);
        exit(1);
    }

    while (!g_iStop) {
        collecter_fils_termines(iSemid, pstShm);

        iRecus = isy_recevoir_udp(iSock, &stMsg, &stCliAddr);
        if (iRecus == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("Erreur recvfrom ServeurISY");
            break;
        }

        collecter_fils_termines(iSemid, pstShm);

        if (iRecus < (ssize_t)sizeof(stMsg)) {
            continue;
        }

        normaliser_message(&stMsg);
        if (inet_ntop(AF_INET, &stCliAddr.sin_addr, cpSenderIp, sizeof(cpSenderIp)) == NULL) {
            isy_copier_chaine(cpSenderIp, DEFAULT_CLIENT_IP, sizeof(cpSenderIp));
        }
        iSenderPort = (int)ntohs(stCliAddr.sin_port);

        if (strcmp(stMsg.Ordre, ORDRE_CON) == 0) {
            traiter_con(iSock, iSemid, pstShm, &stMsg, &stCliAddr,
                        cpSenderIp, iSenderPort);
        } else if (strcmp(stMsg.Ordre, ORDRE_DEC) == 0) {
            traiter_dec(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_LIS) == 0) {
            traiter_lis(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_CRE) == 0) {
            traiter_cre(iSock, iShmid, iSemid, pstShm, &stConf, cpExeGroupe,
                        &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_REJ) == 0) {
            traiter_rej(iSock, iSemid, pstShm, &stConf, &stMsg, &stCliAddr,
                        cpSenderIp, iSenderPort);
        } else if (strcmp(stMsg.Ordre, ORDRE_QUI) == 0) {
            traiter_qui(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_DEL) == 0) {
            traiter_del(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_SUP) == 0) {
            traiter_sup(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else if (strcmp(stMsg.Ordre, ORDRE_FUS) == 0) {
            traiter_fus(iSock, iSemid, pstShm, &stMsg, &stCliAddr);
        } else {
            envoyer_erreur(iSock, &stCliAddr, stMsg.Emetteur, ISY_ERR_INCONNU,
                           "Ordre inconnu");
        }
    }

    arreter_serveur(iSock, iShmid, iSemid, pstShm);
    return 0;
}
