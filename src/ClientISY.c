#include "../include/Commun.h"

#define CLIENT_REPLY_TIMEOUT_SEC 5
#define CLIENT_INPUT_BUF         256

/* Drapeau d'arret positionne par SIGINT / SIGTERM */
static volatile sig_atomic_t g_iStop = 0;

/* Contexte global de nettoyage cote processus parent */
typedef struct {
    int                iSock;
    int                iShmid;
    int                iSemid;
    SHM_Client        *pstShm;
    int                iPipeReadFd;
    int                iDisplayReadFd;
    pid_t              iPidRecepteur;
    struct sockaddr_in stAddrServeur;
    ConfigClient       stConf;
    char               cpExeAffichage[TAILLE_CONF_PATH];
} ClientContexte;

/* Gestionnaire de signal async-signal-safe */
static void gestionnaireSignal(int iSig)
{
    (void)iSig;
    g_iStop = 1;
}

/* Construit le chemin absolu de AffichageISY a partir du repertoire courant ou argv[0] */
static void clientResoudreExeAffichage(const char *cpArgv0, char *cpDest, size_t szDest)
{
    char cpCwd[TAILLE_CONF_PATH];
    char cpDir[TAILLE_CONF_PATH];
    char *cpSlash;

    if (getcwd(cpCwd, sizeof(cpCwd)) == NULL) {
        isy_copier_chaine(cpDest, "./AffichageISY", szDest);
        return;
    }

    if (cpArgv0 != NULL && strchr(cpArgv0, '/') != NULL) {
        isy_copier_chaine(cpDir, cpArgv0, sizeof(cpDir));
        cpSlash = strrchr(cpDir, '/');
        if (cpSlash != NULL) {
            *cpSlash = '\0';
            if (cpDir[0] == '/') {
                snprintf(cpDest, szDest, "%s/AffichageISY", cpDir);
            } else if (cpDir[0] != '\0') {
                snprintf(cpDest, szDest, "%s/%s/AffichageISY", cpCwd, cpDir);
            } else {
                snprintf(cpDest, szDest, "/AffichageISY");
            }
            return;
        }
    }

    snprintf(cpDest, szDest, "%s/AffichageISY", cpCwd);
}

/* Lit une ligne sur stdin sans bufferisation stdio ; retourne 0 OK, 1 trop longue, -1 EINTR, -2 EOF/erreur */
static int clientLireLigne(char *cpBuf, size_t szBuf)
{
    size_t szPos;
    char cCh;
    ssize_t iLus;
    int iTropLong;

    if (cpBuf == NULL || szBuf == 0) {
        return -2;
    }

    szPos = 0;
    iTropLong = 0;

    while (1) {
        iLus = read(STDIN_FILENO, &cCh, 1);
        if (iLus == -1) {
            if (errno == EINTR) {
                if (g_iStop || (szPos == 0 && !iTropLong)) {
                    return -1;
                }
                continue;
            }
            return -2;
        }
        if (iLus == 0) {
            if (szPos == 0 && !iTropLong) {
                return -2;
            }
            break;
        }
        if (cCh == '\n') {
            break;
        }
        if (szPos + 1 < szBuf) {
            cpBuf[szPos++] = cCh;
        } else {
            iTropLong = 1;
        }
    }

    cpBuf[szPos] = '\0';
    if (iTropLong) {
        return 1;
    }
    cpBuf[strcspn(cpBuf, "\r\n")] = '\0';
    return 0;
}

/* Ecrit un ClientEvent sur le pipe d'affichage sans bloquer la reception UDP */
static void clientDisplayPipeEcrire(int iFd, const ClientEvent *pstEv)
{
    const char *cpPtr;
    size_t szReste;
    ssize_t iEcrits;

    if (iFd < 0 || pstEv == NULL) {
        return;
    }

    cpPtr = (const char *)pstEv;
    szReste = sizeof(*pstEv);
    while (szReste > 0) {
        iEcrits = write(iFd, cpPtr, szReste);
        if (iEcrits == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    return;
                }
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (szReste == sizeof(*pstEv)) {
                    return;
                }
                usleep(1000);
                continue;
            }
            return;
        }
        cpPtr += iEcrits;
        szReste -= (size_t)iEcrits;
    }
}

/* Lit exactement sizeof(ClientEvent) octets depuis le pipe d'affichage */
static int clientDisplayPipeLire(int iFd, ClientEvent *pstEv)
{
    char *cpPtr;
    size_t szReste;
    ssize_t iLus;

    if (iFd < 0 || pstEv == NULL) {
        return -1;
    }

    cpPtr = (char *)pstEv;
    szReste = sizeof(*pstEv);
    while (szReste > 0) {
        iLus = read(iFd, cpPtr, szReste);
        if (iLus == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    return -1;
                }
                continue;
            }
            perror("Erreur read pipe affichage");
            return -1;
        }
        if (iLus == 0) {
            return -1;
        }
        cpPtr += iLus;
        szReste -= (size_t)iLus;
    }
    return 0;
}

/* Vide d'eventuels evenements en attente dans le pipe d'affichage */
static void clientDrainerDisplayPipe(int iDisplayReadFd)
{
    ClientEvent stDiscard;
    fd_set stReadFds;
    struct timeval stTv;
    int iSel;

    if (iDisplayReadFd < 0) {
        return;
    }

    while (!g_iStop) {
        FD_ZERO(&stReadFds);
        FD_SET(iDisplayReadFd, &stReadFds);
        stTv.tv_sec = 0;
        stTv.tv_usec = 0;

        iSel = select(iDisplayReadFd + 1, &stReadFds, NULL, NULL, &stTv);
        if (iSel == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    break;
                }
                continue;
            }
            break;
        }
        if (iSel == 0) {
            break;
        }
        if (clientDisplayPipeLire(iDisplayReadFd, &stDiscard) != 0) {
            break;
        }
    }
}

/* Lit une ligne sur stdin au menu principal tout en drainant iDisplayPipe */
static int clientLireLigneMenu(int iDisplayReadFd, char *cpBuf, size_t szBuf)
{
    fd_set stReadFds;
    ClientEvent stDiscard;
    int iMaxFd;
    int iSel;

    if (iDisplayReadFd < 0) {
        return clientLireLigne(cpBuf, szBuf);
    }

    while (!g_iStop) {
        FD_ZERO(&stReadFds);
        FD_SET(STDIN_FILENO, &stReadFds);
        if (iDisplayReadFd >= 0) {
            FD_SET(iDisplayReadFd, &stReadFds);
        }
        iMaxFd = (STDIN_FILENO > iDisplayReadFd) ? STDIN_FILENO : iDisplayReadFd;

        iSel = select(iMaxFd + 1, &stReadFds, NULL, NULL, NULL);
        if (iSel == -1) {
            if (errno == EINTR) {
                return -1;
            }
            perror("Erreur select menu client");
            return -2;
        }

        if (iDisplayReadFd >= 0 && FD_ISSET(iDisplayReadFd, &stReadFds)) {
            if (clientDisplayPipeLire(iDisplayReadFd, &stDiscard) != 0) {
                iDisplayReadFd = -1;
            }
        }

        if (FD_ISSET(STDIN_FILENO, &stReadFds)) {
            return clientLireLigne(cpBuf, szBuf);
        }
    }

    return -1;
}

/* Ecrit exactement sizeof(struct_message) octets sur le pipe interne */
static int clientPipeEcrire(int iFd, const struct_message *pstMsg)
{
    const char *cpPtr;
    size_t szReste;
    ssize_t iEcrits;

    cpPtr = (const char *)pstMsg;
    szReste = sizeof(*pstMsg);
    while (szReste > 0) {
        iEcrits = write(iFd, cpPtr, szReste);
        if (iEcrits == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        cpPtr += iEcrits;
        szReste -= (size_t)iEcrits;
    }
    return 0;
}

/* Lit exactement sizeof(struct_message) octets depuis le pipe avec select timeout */
static int clientPipeLire(int iFd, struct_message *pstMsg, int iTimeoutSec)
{
    fd_set stReadFds;
    struct timeval stTv;
    char *cpPtr;
    size_t szReste;
    ssize_t iLus;
    int iSel;

    cpPtr = (char *)pstMsg;
    szReste = sizeof(*pstMsg);

    while (szReste > 0) {
        FD_ZERO(&stReadFds);
        FD_SET(iFd, &stReadFds);
        stTv.tv_sec = iTimeoutSec;
        stTv.tv_usec = 0;

        iSel = select(iFd + 1, &stReadFds, NULL, NULL, &stTv);
        if (iSel == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    return -1;
                }
                continue;
            }
            perror("Erreur select pipe client");
            return -1;
        }
        if (iSel == 0) {
            return -2;
        }

        iLus = read(iFd, cpPtr, szReste);
        if (iLus == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    return -1;
                }
                continue;
            }
            perror("Erreur read pipe client");
            return -1;
        }
        if (iLus == 0) {
            return -1;
        }

        cpPtr += iLus;
        szReste -= (size_t)iLus;
    }

    return 0;
}

/* Vide d'eventuelles reponses obsoletes en attente dans le pipe interne */
static void clientDrainerPipe(int iPipeReadFd)
{
    struct_message stDiscard;
    fd_set stReadFds;
    struct timeval stTv;
    int iSel;

    while (!g_iStop) {
        FD_ZERO(&stReadFds);
        FD_SET(iPipeReadFd, &stReadFds);
        stTv.tv_sec = 0;
        stTv.tv_usec = 0;

        iSel = select(iPipeReadFd + 1, &stReadFds, NULL, NULL, &stTv);
        if (iSel <= 0) {
            break;
        }
        if (clientPipeLire(iPipeReadFd, &stDiscard, 1) != 0) {
            break;
        }
    }
}

/* Envoie une requete UDP et attend ACK/ERR via le pipe du recepteur */
/* Retourne 0 sur ACK, 1 sur ERR, -1 erreur/interruption, -2 timeout */
static int clientEnvoyerEtAttendre(ClientContexte *pstCtx, const struct sockaddr_in *pstDest,
                                   const struct_message *pstReq, struct_message *pstRep,
                                   int iTimeoutSec)
{
    int iRet;

    clientDrainerPipe(pstCtx->iPipeReadFd);

    if (isy_envoyer_udp(pstCtx->iSock, pstReq, pstDest) != 0) {
        return -1;
    }

    iRet = clientPipeLire(pstCtx->iPipeReadFd, pstRep, iTimeoutSec);
    if (iRet != 0) {
        return iRet;
    }

    if (strcmp(pstRep->Ordre, ORDRE_ACK) == 0) {
        return 0;
    }
    return 1;
}

/* Construit un struct_message vierge avec l'emetteur configure */
static void clientInitMsg(const ClientContexte *pstCtx, struct_message *pstMsg, const char *cpOrdre)
{
    memset(pstMsg, 0, sizeof(*pstMsg));
    isy_copier_chaine(pstMsg->Ordre, cpOrdre, sizeof(pstMsg->Ordre));
    isy_copier_chaine(pstMsg->Emetteur, pstCtx->stConf.cpLogin, sizeof(pstMsg->Emetteur));
}

/* Verifie si la notification indique une exclusion de l'utilisateur ou suppression du groupe */
static int clientNotifFinParticipation(const char *cpTexte, const char *cpLogin, const char *cpGroupe)
{
    char cpMotifExcl[96];
    char cpMotifSupp[96];

    snprintf(cpMotifExcl, sizeof(cpMotifExcl), "Membre %s supprime du groupe ", cpLogin);
    if (strstr(cpTexte, cpMotifExcl) != NULL) {
        return 1;
    }

    snprintf(cpMotifSupp, sizeof(cpMotifSupp), "Groupe %s supprime", cpGroupe);
    if (strstr(cpTexte, cpMotifSupp) != NULL) {
        return 1;
    }

    return 0;
}

/* Processus fils recepteur UDP : unique lecteur de la socket client */
static void boucleRecepteurUdp(int iSock, int iPipeWriteFd, int iDisplayWriteFd,
                               int iSemid, SHM_Client *pstShm)
{
    struct_message stMsg;
    ClientEvent stEvDisplay;
    struct sockaddr_in stSrc;
    ssize_t iRecus;
    int iIdx;
    int iSlot;
    int iReveil[MAX_AFFICHAGES];
    int iEstRed;
    int iEstFin;

    while (!g_iStop) {
        iRecus = isy_recevoir_udp(iSock, &stMsg, &stSrc);
        if (iRecus <= 0) {
            if (iRecus == -1 && errno == EINTR) {
                if (g_iStop) {
                    break;
                }
                continue;
            }
            if (g_iStop) {
                break;
            }
            continue;
        }

        if (strcmp(stMsg.Ordre, ORDRE_ACK) == 0 || strcmp(stMsg.Ordre, ORDRE_ERR) == 0) {
            if (clientPipeEcrire(iPipeWriteFd, &stMsg) != 0) {
                break;
            }
            continue;
        }

        if (strcmp(stMsg.Ordre, ORDRE_MES) == 0 ||
            strcmp(stMsg.Ordre, ORDRE_NOT) == 0 ||
            strcmp(stMsg.Ordre, ORDRE_HIS) == 0 ||
            strcmp(stMsg.Ordre, ORDRE_PRV) == 0 ||
            strcmp(stMsg.Ordre, ORDRE_RED) == 0) {
            memset(iReveil, 0, sizeof(iReveil));
            iEstRed = (strcmp(stMsg.Ordre, ORDRE_RED) == 0);
            iEstFin = 0;

            if (isy_sem_p(iSemid, SEM_CLI_MUTEX) == -1) {
                break;
            }

            if (pstShm->iClientArret) {
                isy_sem_v(iSemid, SEM_CLI_MUTEX);
                break;
            }

            iIdx = pstShm->iWriteIdx;
            memset(&pstShm->stEvents[iIdx], 0, sizeof(pstShm->stEvents[iIdx]));
            pstShm->stEvents[iIdx].ulSeq = pstShm->ulNextSeq++;
            isy_copier_chaine(pstShm->stEvents[iIdx].cpGroupe, stMsg.Groupe,
                              sizeof(pstShm->stEvents[iIdx].cpGroupe));
            isy_copier_chaine(pstShm->stEvents[iIdx].cpOrdre, stMsg.Ordre,
                              sizeof(pstShm->stEvents[iIdx].cpOrdre));
            isy_copier_chaine(pstShm->stEvents[iIdx].cpEmetteur, stMsg.Emetteur,
                              sizeof(pstShm->stEvents[iIdx].cpEmetteur));
            isy_copier_chaine(pstShm->stEvents[iIdx].cpTexte, stMsg.Texte,
                              sizeof(pstShm->stEvents[iIdx].cpTexte));

            if (strcmp(stMsg.Ordre, ORDRE_HIS) == 0) {
                pstShm->stEvents[iIdx].iNouveauPort = stMsg.iCodeRetour;
            } else if (iEstRed) {
                isy_copier_chaine(pstShm->stEvents[iIdx].cpNouveauGroupe, stMsg.Cible,
                                  sizeof(pstShm->stEvents[iIdx].cpNouveauGroupe));
                isy_copier_chaine(pstShm->stEvents[iIdx].cpNouveauMod, stMsg.Emetteur,
                                  sizeof(pstShm->stEvents[iIdx].cpNouveauMod));
                pstShm->stEvents[iIdx].iNouveauPort = stMsg.iPort;
            }

            pstShm->iWriteIdx = (iIdx + 1) % SHM_EVENT_BUF;
            if (pstShm->iCount < SHM_EVENT_BUF) {
                pstShm->iCount++;
            }
            stEvDisplay = pstShm->stEvents[iIdx];

            if (strcmp(stMsg.Ordre, ORDRE_NOT) == 0) {
                iEstFin = clientNotifFinParticipation(stMsg.Texte, pstShm->cpNomClient, stMsg.Groupe);
            }

            for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
                if (pstShm->stSlots[iSlot].iActif &&
                    !pstShm->stSlots[iSlot].iFermerSlot &&
                    strcmp(pstShm->stSlots[iSlot].cpGroupe, stMsg.Groupe) == 0) {
                    iReveil[iSlot] = 1;
                    if (iEstRed) {
                        isy_copier_chaine(pstShm->stSlots[iSlot].cpGroupe, stMsg.Cible,
                                          sizeof(pstShm->stSlots[iSlot].cpGroupe));
                        isy_copier_chaine(pstShm->stSlots[iSlot].cpModerateur, stMsg.Emetteur,
                                          sizeof(pstShm->stSlots[iSlot].cpModerateur));
                        pstShm->stSlots[iSlot].iPortGroupe = stMsg.iPort;
                    } else if (iEstFin) {
                        /* Marque la sortie du groupe tout en laissant AffichageISY afficher la notif */
                        pstShm->stSlots[iSlot].iPortGroupe = 0;
                    }
                }
            }

            isy_sem_v(iSemid, SEM_CLI_MUTEX);

            for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
                if (iReveil[iSlot]) {
                    isy_sem_v(iSemid, SEM_CLI_SLOT_BASE + iSlot);
                }
            }

            clientDisplayPipeEcrire(iDisplayWriteFd, &stEvDisplay);
        }
    }
}

/* Ferme un slot AffichageISY et attend sa terminaison si processus fils direct */
static void clientFermerSlot(ClientContexte *pstCtx, int iSlot)
{
    pid_t iPid;
    int iStatus;

    if (iSlot < 0 || iSlot >= MAX_AFFICHAGES) {
        return;
    }

    iPid = 0;
    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        if (pstCtx->pstShm->stSlots[iSlot].iActif) {
            pstCtx->pstShm->stSlots[iSlot].iFermerSlot = 1;
            iPid = pstCtx->pstShm->stSlots[iSlot].iPidAffichage;
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }

    isy_sem_v(pstCtx->iSemid, SEM_CLI_SLOT_BASE + iSlot);

    if (iPid > 0) {
        while (waitpid(iPid, &iStatus, 0) == -1 && errno == EINTR) {
        }
    } else {
        usleep(50000);
    }

    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        memset(&pstCtx->pstShm->stSlots[iSlot], 0, sizeof(pstCtx->pstShm->stSlots[iSlot]));
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }
}

/* Nettoie une chaine pour construire un nom de fichier log sur */
static void clientNettoyerNomFichier(const char *cpSrc, char *cpDest, size_t szDest)
{
    size_t szIdx;

    szIdx = 0;
    while (cpSrc != NULL && cpSrc[szIdx] != '\0' && szIdx + 1 < szDest) {
        unsigned char uc = (unsigned char)cpSrc[szIdx];
        if (isalnum(uc) || uc == '_' || uc == '-') {
            cpDest[szIdx] = (char)uc;
        } else {
            cpDest[szIdx] = '_';
        }
        szIdx++;
    }
    cpDest[szIdx] = '\0';
}

/* Lance AffichageISY en mode headless ou terminal graphique */
static int clientLancerAffichage(ClientContexte *pstCtx, int iSlot, const char *cpGroupe)
{
    char szShmid[32];
    char szSemid[32];
    char szSlot[16];
    char cpLoginClean[MAX_NOM];
    char cpGroupeClean[MAX_GROUPE_NOM];
    char cpLogPath[TAILLE_CONF_PATH];
    const char *cpNoTermEnv;
    int iModeHeadless;
    pid_t iPid;
    int iLogFd;
    int iNullFd;
#if defined(__APPLE__)
    int iStatus;
#endif

    snprintf(szShmid, sizeof(szShmid), "%d", pstCtx->iShmid);
    snprintf(szSemid, sizeof(szSemid), "%d", pstCtx->iSemid);
    snprintf(szSlot, sizeof(szSlot), "%d", iSlot);

    cpNoTermEnv = getenv("ISY_NO_TERMINAL");
    iModeHeadless = 0;
    if (cpNoTermEnv != NULL && cpNoTermEnv[0] != '\0' && strcmp(cpNoTermEnv, "0") != 0) {
        iModeHeadless = 1;
    } else if (strcmp(pstCtx->stConf.cpTerminal, "none") == 0 ||
               strcmp(pstCtx->stConf.cpTerminal, "headless") == 0) {
        iModeHeadless = 1;
    }
#if !defined(__APPLE__)
    else if (strcmp(pstCtx->stConf.cpTerminal, "auto") == 0 && getenv("DISPLAY") == NULL) {
        iModeHeadless = 1;
    }
#endif

    fflush(stdout);
    iPid = fork();
    if (iPid == -1) {
        perror("Erreur fork AffichageISY");
        return -1;
    }

    if (iPid == 0) {
        if (iModeHeadless) {
            clientNettoyerNomFichier(pstCtx->stConf.cpLogin, cpLoginClean, sizeof(cpLoginClean));
            clientNettoyerNomFichier(cpGroupe, cpGroupeClean, sizeof(cpGroupeClean));
            snprintf(cpLogPath, sizeof(cpLogPath), "/tmp/affichage_%s_%s.log",
                     cpLoginClean, cpGroupeClean);

            iLogFd = open(cpLogPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (iLogFd == -1) {
                perror("Erreur ouverture log AffichageISY");
                _exit(127);
            }
            if (dup2(iLogFd, STDOUT_FILENO) == -1 || dup2(iLogFd, STDERR_FILENO) == -1) {
                perror("Erreur dup2 log AffichageISY");
                _exit(127);
            }
            close(iLogFd);

            iNullFd = open("/dev/null", O_RDONLY);
            if (iNullFd != -1) {
                dup2(iNullFd, STDIN_FILENO);
                close(iNullFd);
            }

            execl(pstCtx->cpExeAffichage, "AffichageISY", szShmid, szSemid, szSlot, (char *)NULL);
            perror("Erreur execl AffichageISY");
            _exit(127);
        }

#if defined(__APPLE__)
        {
            char cpScript[TAILLE_CONF_PATH * 2];
            snprintf(cpScript, sizeof(cpScript),
                     "tell application \"Terminal\" to do script \"'%s' %s %s %s\"",
                     pstCtx->cpExeAffichage, szShmid, szSemid, szSlot);
            execlp("osascript", "osascript", "-e", cpScript, (char *)NULL);
            perror("Erreur execlp osascript");
            _exit(127);
        }
#else
        {
            char cpTitre[96];
            snprintf(cpTitre, sizeof(cpTitre), "ISY - %s", cpGroupe);
            execlp("xterm", "xterm", "-title", cpTitre, "-e",
                   pstCtx->cpExeAffichage, szShmid, szSemid, szSlot, (char *)NULL);
            perror("Erreur execlp xterm");
            _exit(127);
        }
#endif
    }

    if (iModeHeadless) {
        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            pstCtx->pstShm->stSlots[iSlot].iPidAffichage = iPid;
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }
    } else {
#if defined(__APPLE__)
        /* osascript rend la main immediatement apres ouverture de Terminal.app */
        while (waitpid(iPid, &iStatus, 0) == -1 && errno == EINTR) {
        }
        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            pstCtx->pstShm->stSlots[iSlot].iPidAffichage = 0;
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }
#else
        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            pstCtx->pstShm->stSlots[iSlot].iPidAffichage = iPid;
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }
#endif
    }

    return 0;
}

/* Authentifie le client aupres du serveur (config auto ou invite Se loguer) */
static int clientAuthentifier(ClientContexte *pstCtx)
{
    struct_message stReq;
    struct_message stRep;
    char cpBuf[CLIENT_INPUT_BUF];
    int iEssaiAuto;
    int iRet;

    iEssaiAuto = (pstCtx->stConf.cpLogin[0] != '\0' && pstCtx->stConf.cpPassword[0] != '\0');

    while (!g_iStop) {
        if (!iEssaiAuto) {
            printf("Se loguer\n");
            printf("Login : ");
            fflush(stdout);
            iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
            if (iRet == -2) {
                return -1;
            }
            if (iRet == -1) {
                continue;
            }
            if (iRet == 1 || strlen(cpBuf) >= MAX_NOM) {
                printf("Login trop long (max %d caracteres)\n", MAX_NOM - 1);
                continue;
            }
            isy_trim(cpBuf);
            if (cpBuf[0] == '\0') {
                continue;
            }
            isy_copier_chaine(pstCtx->stConf.cpLogin, cpBuf, sizeof(pstCtx->stConf.cpLogin));

            printf("Mot de passe : ");
            fflush(stdout);
            iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
            if (iRet == -2) {
                return -1;
            }
            if (iRet == -1) {
                continue;
            }
            if (iRet == 1 || strlen(cpBuf) >= MAX_MDP) {
                printf("Mot de passe trop long (max %d caracteres)\n", MAX_MDP - 1);
                continue;
            }
            isy_trim(cpBuf);
            isy_copier_chaine(pstCtx->stConf.cpPassword, cpBuf, sizeof(pstCtx->stConf.cpPassword));

            if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
                isy_copier_chaine(pstCtx->pstShm->cpNomClient, pstCtx->stConf.cpLogin,
                                  sizeof(pstCtx->pstShm->cpNomClient));
                isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
            }
        }
        iEssaiAuto = 0;

        clientInitMsg(pstCtx, &stReq, ORDRE_CON);
        isy_copier_chaine(stReq.MotDePasse, pstCtx->stConf.cpPassword, sizeof(stReq.MotDePasse));
        if (strcmp(pstCtx->stConf.cpClientIp, "0.0.0.0") != 0) {
            isy_copier_chaine(stReq.Ip, pstCtx->stConf.cpClientIp, sizeof(stReq.Ip));
        }
        stReq.iPort = pstCtx->stConf.iClientPort;

        iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur,
                                       &stReq, &stRep, CLIENT_REPLY_TIMEOUT_SEC);
        if (iRet == 0) {
            return 0;
        }
        if (iRet == 1) {
            printf("Authentification refusee : %s\n", stRep.Texte);
        } else if (iRet == -2) {
            printf("Serveur injoignable (timeout)\n");
            return -1;
        } else {
            return -1;
        }
    }

    return -1;
}

/* Affiche le prompt de saisie du dialogue actif */
static void clientAfficherPromptDialogue(int iModeCmd)
{
    if (iModeCmd) {
        printf("Commande : ");
    } else {
        printf("Message : ");
    }
    fflush(stdout);
}

/* Lit l'etat courant d'un slot AffichageISY sous mutex */
static void clientLireEtatSlot(ClientContexte *pstCtx, int iSlot,
                               int *piPortActuel, char *cpGroupeActuel,
                               size_t szGroupeActuel)
{
    *piPortActuel = 0;
    if (cpGroupeActuel != NULL && szGroupeActuel > 0) {
        cpGroupeActuel[0] = '\0';
    }

    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        if (pstCtx->pstShm->stSlots[iSlot].iActif &&
            !pstCtx->pstShm->stSlots[iSlot].iFermerSlot) {
            *piPortActuel = pstCtx->pstShm->stSlots[iSlot].iPortGroupe;
            if (cpGroupeActuel != NULL && szGroupeActuel > 0) {
                isy_copier_chaine(cpGroupeActuel,
                                  pstCtx->pstShm->stSlots[iSlot].cpGroupe,
                                  szGroupeActuel);
            }
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }
}

/* Formate un evenement recu sur iDisplayPipe s'il concerne le groupe actif */
static int clientAfficherEventDialogue(const ClientEvent *pstEv,
                                       char *cpGroupeActuel,
                                       size_t szGroupeActuel,
                                       int *piPortActuel,
                                       int *piPromptEfface,
                                       int iIsTty)
{
    if (strcmp(pstEv->cpGroupe, cpGroupeActuel) != 0) {
        return 0;
    }

    if (!(*piPromptEfface)) {
        if (iIsTty) {
            printf("\r\033[K");
        } else {
            printf("\n");
        }
        *piPromptEfface = 1;
    }

    if (strcmp(pstEv->cpOrdre, ORDRE_MES) == 0) {
        printf("Message de %s : %s\n", pstEv->cpEmetteur, pstEv->cpTexte);
    } else if (strcmp(pstEv->cpOrdre, ORDRE_NOT) == 0) {
        printf("%s\n", pstEv->cpTexte);
    } else if (strcmp(pstEv->cpOrdre, ORDRE_HIS) == 0) {
        if (pstEv->iNouveauPort == 1) {
            printf("[Historique] %s\n", pstEv->cpTexte);
        } else {
            printf("[Historique] Message de %s : %s\n",
                   pstEv->cpEmetteur, pstEv->cpTexte);
        }
    } else if (strcmp(pstEv->cpOrdre, ORDRE_PRV) == 0) {
        printf("[Prive de %s] : %s\n", pstEv->cpEmetteur, pstEv->cpTexte);
    } else if (strcmp(pstEv->cpOrdre, ORDRE_RED) == 0) {
        isy_copier_chaine(cpGroupeActuel, pstEv->cpNouveauGroupe, szGroupeActuel);
        if (pstEv->iNouveauPort > 0) {
            *piPortActuel = pstEv->iNouveauPort;
        }
        printf("[Fusion] Groupe redirige vers %s (moderateur %s)\n",
               pstEv->cpNouveauGroupe, pstEv->cpNouveauMod);
    }

    return 1;
}

/* Execute une ligne saisie dans le dialogue actif ; retourne 1 pour quitter, 0 sinon */
static int clientExecuterLigneDialogue(ClientContexte *pstCtx, const char *cpLigneIn,
                                       const char *cpGroupeActuel, int iPortActuel,
                                       int *piModeCmd)
{
    char cpLigne[CLIENT_INPUT_BUF];
    char cpPseudo[MAX_NOM];
    char cpCorps[CLIENT_INPUT_BUF];
    struct sockaddr_in stAddrGroupe;
    struct_message stReq;
    struct_message stRep;
    char *cpSep;
    int iRet;

    isy_copier_chaine(cpLigne, cpLigneIn, sizeof(cpLigne));

    if (strcmp(cpLigne, "quit") == 0) {
        return 1;
    }
    if (strcmp(cpLigne, "cmd") == 0) {
        *piModeCmd = 1;
        return 0;
    }
    if (strcmp(cpLigne, "msg") == 0) {
        *piModeCmd = 0;
        return 0;
    }

    memset(&stAddrGroupe, 0, sizeof(stAddrGroupe));
    stAddrGroupe.sin_family = AF_INET;
    stAddrGroupe.sin_port = htons((uint16_t)iPortActuel);
    stAddrGroupe.sin_addr = pstCtx->stAddrServeur.sin_addr;

    if (!(*piModeCmd)) {
        if (cpLigne[0] == '@') {
            cpSep = strpbrk(cpLigne + 1, " \t");
            if (cpSep == NULL) {
                printf("Format prive : @pseudo <message>\n");
                return 0;
            }
            *cpSep = '\0';
            isy_copier_chaine(cpPseudo, cpLigne + 1, sizeof(cpPseudo));
            isy_copier_chaine(cpCorps, cpSep + 1, sizeof(cpCorps));
            isy_trim(cpPseudo);
            isy_trim(cpCorps);

            if (cpPseudo[0] == '\0' || cpCorps[0] == '\0') {
                printf("Format prive : @pseudo <message>\n");
                return 0;
            }
            if (strlen(cpCorps) >= MAX_TEXTE) {
                printf("Message trop long (max %d caracteres)\n", MAX_TEXTE - 1);
                return 0;
            }

            clientInitMsg(pstCtx, &stReq, ORDRE_PRV);
            isy_copier_chaine(stReq.Groupe, cpGroupeActuel, sizeof(stReq.Groupe));
            isy_copier_chaine(stReq.Cible, cpPseudo, sizeof(stReq.Cible));
            isy_copier_chaine(stReq.Texte, cpCorps, sizeof(stReq.Texte));

            iRet = clientEnvoyerEtAttendre(pstCtx, &stAddrGroupe, &stReq, &stRep,
                                           CLIENT_REPLY_TIMEOUT_SEC);
            if (iRet == 1) {
                printf("Erreur message prive : %s\n", stRep.Texte);
            } else if (iRet == -2) {
                printf("Groupe injoignable (timeout)\n");
            }
        } else {
            if (strlen(cpLigne) >= MAX_TEXTE) {
                printf("Message trop long (max %d caracteres)\n", MAX_TEXTE - 1);
                return 0;
            }

            clientInitMsg(pstCtx, &stReq, ORDRE_MES);
            isy_copier_chaine(stReq.Groupe, cpGroupeActuel, sizeof(stReq.Groupe));
            isy_copier_chaine(stReq.Texte, cpLigne, sizeof(stReq.Texte));
            isy_envoyer_udp(pstCtx->iSock, &stReq, &stAddrGroupe);
        }
        return 0;
    }

    /* Mode commande */
    if (strcmp(cpLigne, "list") == 0) {
        clientInitMsg(pstCtx, &stReq, ORDRE_LST);
        isy_copier_chaine(stReq.Groupe, cpGroupeActuel, sizeof(stReq.Groupe));

        iRet = clientEnvoyerEtAttendre(pstCtx, &stAddrGroupe, &stReq, &stRep,
                                       CLIENT_REPLY_TIMEOUT_SEC);
        if (iRet == 0) {
            size_t szLen = strlen(stRep.Texte);
            if (szLen == 0) {
                printf("Aucun membre\n");
            } else if (stRep.Texte[szLen - 1] == '\n') {
                printf("%s", stRep.Texte);
            } else {
                printf("%s\n", stRep.Texte);
            }
        } else if (iRet == 1) {
            printf("Erreur list : %s\n", stRep.Texte);
        } else if (iRet == -2) {
            printf("Groupe injoignable (timeout)\n");
        }
    } else if (strcmp(cpLigne, "stats") == 0) {
        clientInitMsg(pstCtx, &stReq, ORDRE_STA);
        isy_copier_chaine(stReq.Groupe, cpGroupeActuel, sizeof(stReq.Groupe));

        iRet = clientEnvoyerEtAttendre(pstCtx, &stAddrGroupe, &stReq, &stRep,
                                       CLIENT_REPLY_TIMEOUT_SEC);
        if (iRet == 0) {
            size_t szLen = strlen(stRep.Texte);
            if (szLen > 0 && stRep.Texte[szLen - 1] == '\n') {
                printf("%s", stRep.Texte);
            } else {
                printf("%s\n", stRep.Texte);
            }
        } else if (iRet == 1) {
            printf("Erreur stats : %s\n", stRep.Texte);
        } else if (iRet == -2) {
            printf("Groupe injoignable (timeout)\n");
        }
    } else if (strncmp(cpLigne, "Delete ", 7) == 0 || strncmp(cpLigne, "delete ", 7) == 0) {
        isy_copier_chaine(cpPseudo, cpLigne + 7, sizeof(cpPseudo));
        isy_trim(cpPseudo);
        if (cpPseudo[0] == '\0') {
            printf("Usage : Delete <membre>\n");
            return 0;
        }

        clientInitMsg(pstCtx, &stReq, ORDRE_DEL);
        isy_copier_chaine(stReq.Groupe, cpGroupeActuel, sizeof(stReq.Groupe));
        isy_copier_chaine(stReq.Cible, cpPseudo, sizeof(stReq.Cible));

        iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                       CLIENT_REPLY_TIMEOUT_SEC);
        if (iRet == 1) {
            printf("Erreur exclusion : %s\n", stRep.Texte);
        } else if (iRet == -2) {
            printf("Serveur injoignable (timeout)\n");
        }
    } else {
        printf("Commande inconnue (disponibles : list, stats, Delete <membre>, msg, quit)\n");
    }

    return 0;
}

/* Boucle de dialogue sur un groupe rejoint (slot actif) avec affichage temps reel */
static int clientBoucleDialogue(ClientContexte *pstCtx, int iSlot)
{
    char cpLigne[CLIENT_INPUT_BUF];
    char cpGroupeActuel[MAX_GROUPE_NOM];
    char cpGroupeTmp[MAX_GROUPE_NOM];
    ClientEvent stEv;
    fd_set stReadFds;
    fd_set stDrainFds;
    struct timeval stTvZero;
    int iPortActuel;
    int iModeCmd;
    int iIsTty;
    int iMaxFd;
    int iSel;
    int iPromptEfface;
    int iExclu;
    int iTropLong;
    int iEofAttente;
    size_t szPos;
    ssize_t iLus;
    char cCh;

    printf("Tapez quit pour revenir au menu, cmd pour entrer une commande, msg pour revenir aux messages\n");
    fflush(stdout);

    clientLireEtatSlot(pstCtx, iSlot, &iPortActuel, cpGroupeActuel, sizeof(cpGroupeActuel));
    if (iPortActuel <= 0 || cpGroupeActuel[0] == '\0') {
        printf("Vous n etes plus membre du groupe %s\n", cpGroupeActuel);
        return 0;
    }

    iModeCmd = 0;
    iIsTty = isatty(STDIN_FILENO);
    szPos = 0;
    iTropLong = 0;
    iEofAttente = 0;

    clientAfficherPromptDialogue(iModeCmd);

    while (!g_iStop) {
        FD_ZERO(&stReadFds);
        FD_SET(STDIN_FILENO, &stReadFds);
        iMaxFd = STDIN_FILENO;
        if (pstCtx->iDisplayReadFd >= 0) {
            FD_SET(pstCtx->iDisplayReadFd, &stReadFds);
            if (pstCtx->iDisplayReadFd > iMaxFd) {
                iMaxFd = pstCtx->iDisplayReadFd;
            }
        }

        iSel = select(iMaxFd + 1, &stReadFds, NULL, NULL, NULL);
        if (iSel == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    break;
                }
                continue;
            }
            perror("Erreur select dialogue client");
            return -1;
        }

        if (pstCtx->iDisplayReadFd >= 0 && FD_ISSET(pstCtx->iDisplayReadFd, &stReadFds)) {
            iPromptEfface = 0;
            iExclu = 0;

            while (!g_iStop) {
                if (clientDisplayPipeLire(pstCtx->iDisplayReadFd, &stEv) != 0) {
                    close(pstCtx->iDisplayReadFd);
                    pstCtx->iDisplayReadFd = -1;
                    break;
                }

                if (clientAfficherEventDialogue(&stEv, cpGroupeActuel, sizeof(cpGroupeActuel),
                                                &iPortActuel, &iPromptEfface, iIsTty)) {
                    if (strcmp(stEv.cpOrdre, ORDRE_NOT) == 0) {
                        clientLireEtatSlot(pstCtx, iSlot, &iPortActuel,
                                           cpGroupeTmp, sizeof(cpGroupeTmp));
                        if (iPortActuel <= 0) {
                            iExclu = 1;
                            break;
                        }
                    }
                }

                FD_ZERO(&stDrainFds);
                FD_SET(pstCtx->iDisplayReadFd, &stDrainFds);
                stTvZero.tv_sec = 0;
                stTvZero.tv_usec = 0;
                if (select(pstCtx->iDisplayReadFd + 1, &stDrainFds, NULL, NULL, &stTvZero) <= 0) {
                    break;
                }
            }

            if (iExclu) {
                printf("Vous n etes plus membre du groupe %s\n", cpGroupeActuel);
                fflush(stdout);
                return 0;
            }
            if (iPromptEfface) {
                clientAfficherPromptDialogue(iModeCmd);
                if (iIsTty && szPos > 0) {
                    printf("%.*s", (int)szPos, cpLigne);
                    fflush(stdout);
                }
            }
        }

        if (FD_ISSET(STDIN_FILENO, &stReadFds)) {
            iLus = read(STDIN_FILENO, &cCh, 1);
            if (iLus == -1) {
                if (errno == EINTR) {
                    if (g_iStop) {
                        break;
                    }
                    continue;
                }
                return -2;
            }
            if (iLus == 0) {
                if (szPos == 0 && !iTropLong) {
                    return -2;
                }
                iEofAttente = 1;
            } else if (cCh != '\n') {
                if (szPos + 1 < sizeof(cpLigne)) {
                    cpLigne[szPos++] = cCh;
                } else {
                    iTropLong = 1;
                }
                continue;
            }

            cpLigne[szPos] = '\0';
            szPos = 0;
            if (iTropLong) {
                iTropLong = 0;
                printf("Saisie trop longue (max %d caracteres)\n", MAX_TEXTE - 1);
                if (iEofAttente) {
                    return -2;
                }
                clientAfficherPromptDialogue(iModeCmd);
                continue;
            }

            isy_trim(cpLigne);
            if (cpLigne[0] == '\0') {
                if (iEofAttente) {
                    return -2;
                }
                clientAfficherPromptDialogue(iModeCmd);
                continue;
            }

            /* Relire l'etat du slot avant envoi (fusion / exclusion possible) */
            clientLireEtatSlot(pstCtx, iSlot, &iPortActuel, cpGroupeActuel, sizeof(cpGroupeActuel));
            if (iPortActuel <= 0) {
                printf("Vous n etes plus membre du groupe %s\n", cpGroupeActuel);
                fflush(stdout);
                return 0;
            }

            if (clientExecuterLigneDialogue(pstCtx, cpLigne, cpGroupeActuel,
                                            iPortActuel, &iModeCmd) == 1) {
                return 0;
            }

            if (iEofAttente) {
                return -2;
            }
            clientAfficherPromptDialogue(iModeCmd);
        }
    }

    return 0;
}

/* Action 0 : Creation de groupe */
static int clientActionCreerGroupe(ClientContexte *pstCtx)
{
    char cpBuf[CLIENT_INPUT_BUF];
    char cpNom[MAX_GROUPE_NOM];
    char cpMdp[MAX_MDP];
    int iMaxMembres;
    int iRet;
    struct_message stReq;
    struct_message stRep;

    printf("Saisire le nom du groupe\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_copier_chaine(cpNom, cpBuf, sizeof(cpNom));

    printf("Nombre maximum de membres (defaut %d) :\n", DEFAULT_MAX_MEMBRES);
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    iMaxMembres = DEFAULT_MAX_MEMBRES;
    if (iRet == 0) {
        isy_trim(cpBuf);
        if (cpBuf[0] != '\0') {
            iMaxMembres = atoi(cpBuf);
            if (iMaxMembres <= 0 || iMaxMembres > MAX_MEMBRES_GRP) {
                iMaxMembres = DEFAULT_MAX_MEMBRES;
            }
        }
    }

    printf("Mot de passe du groupe (Entree pour aucun) :\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    cpMdp[0] = '\0';
    if (iRet == 0) {
        isy_trim(cpBuf);
        if (strlen(cpBuf) >= MAX_MDP) {
            printf("Mot de passe trop long\n");
            return 0;
        }
        isy_copier_chaine(cpMdp, cpBuf, sizeof(cpMdp));
    }

    printf("Envoi de la demande au serveur\n");
    fflush(stdout);

    clientInitMsg(pstCtx, &stReq, ORDRE_CRE);
    isy_copier_chaine(stReq.Groupe, cpNom, sizeof(stReq.Groupe));
    isy_copier_chaine(stReq.MotDePasse, cpMdp, sizeof(stReq.MotDePasse));
    stReq.iMaxMembres = iMaxMembres;

    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 0) {
        printf("Groupe cree !\n");
    } else if (iRet == 1) {
        printf("Erreur creation groupe : %s\n", stRep.Texte);
    } else if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
    }

    return 0;
}

/* Action 1 : Rejoindre un groupe et lancer son AffichageISY */
static int clientActionRejoindreGroupe(ClientContexte *pstCtx)
{
    char cpBuf[CLIENT_INPUT_BUF];
    char cpNom[MAX_GROUPE_NOM];
    char cpMdp[MAX_MDP];
    struct_message stReq;
    struct_message stRep;
    unsigned long ulSeqAvantRej;
    int iRet;
    int iSlot;
    int iK;
    int iOldSlot;

    printf("Saisire le nom du groupe\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_copier_chaine(cpNom, cpBuf, sizeof(cpNom));

    /* Nettoie un eventuel ancien slot deja quitte/exclu portant le meme nom */
    iOldSlot = -1;
    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        for (iK = 0; iK < MAX_AFFICHAGES; iK++) {
            if (pstCtx->pstShm->stSlots[iK].iActif &&
                pstCtx->pstShm->stSlots[iK].iPortGroupe <= 0 &&
                strcmp(pstCtx->pstShm->stSlots[iK].cpGroupe, cpNom) == 0) {
                iOldSlot = iK;
                break;
            }
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }
    if (iOldSlot != -1) {
        clientFermerSlot(pstCtx, iOldSlot);
    }

    ulSeqAvantRej = 0;
    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        if (pstCtx->pstShm->ulNextSeq > 0) {
            ulSeqAvantRej = pstCtx->pstShm->ulNextSeq - 1;
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }
    clientDrainerDisplayPipe(pstCtx->iDisplayReadFd);

    cpMdp[0] = '\0';
    clientInitMsg(pstCtx, &stReq, ORDRE_REJ);
    isy_copier_chaine(stReq.Groupe, cpNom, sizeof(stReq.Groupe));
    if (strcmp(pstCtx->stConf.cpClientIp, "0.0.0.0") != 0) {
        isy_copier_chaine(stReq.Ip, pstCtx->stConf.cpClientIp, sizeof(stReq.Ip));
    }
    stReq.iPort = pstCtx->stConf.iClientPort;

    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 1 && stRep.iCodeRetour == ISY_ERR_MDP_GROUPE) {
        printf("Mot de passe du groupe :\n");
        fflush(stdout);
        iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
        if (iRet == -2) {
            return -2;
        }
        if (iRet != 0 || strlen(cpBuf) >= MAX_MDP) {
            printf("Mot de passe invalide\n");
            return 0;
        }
        isy_trim(cpBuf);
        isy_copier_chaine(cpMdp, cpBuf, sizeof(cpMdp));
        isy_copier_chaine(stReq.MotDePasse, cpMdp, sizeof(stReq.MotDePasse));

        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            if (pstCtx->pstShm->ulNextSeq > 0) {
                ulSeqAvantRej = pstCtx->pstShm->ulNextSeq - 1;
            }
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }
        clientDrainerDisplayPipe(pstCtx->iDisplayReadFd);

        iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                       CLIENT_REPLY_TIMEOUT_SEC);
    }

    if (iRet == 1) {
        printf("Erreur connexion groupe : %s\n", stRep.Texte);
        return 0;
    }
    if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
        return 0;
    }
    if (iRet != 0) {
        return 0;
    }

    iSlot = -1;
    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        for (iK = 0; iK < MAX_AFFICHAGES; iK++) {
            if (!pstCtx->pstShm->stSlots[iK].iActif) {
                iSlot = iK;
                memset(&pstCtx->pstShm->stSlots[iSlot], 0, sizeof(pstCtx->pstShm->stSlots[iSlot]));
                pstCtx->pstShm->stSlots[iSlot].iActif = 1;
                pstCtx->pstShm->stSlots[iSlot].iFermerSlot = 0;
                pstCtx->pstShm->stSlots[iSlot].iPortGroupe = stRep.iPort;
                pstCtx->pstShm->stSlots[iSlot].ulLastSeq = ulSeqAvantRej;
                isy_copier_chaine(pstCtx->pstShm->stSlots[iSlot].cpGroupe, cpNom,
                                  sizeof(pstCtx->pstShm->stSlots[iSlot].cpGroupe));
                isy_copier_chaine(pstCtx->pstShm->stSlots[iSlot].cpModerateur, stRep.Cible,
                                  sizeof(pstCtx->pstShm->stSlots[iSlot].cpModerateur));
                break;
            }
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }

    if (iSlot == -1) {
        printf("Nombre maximum d affichages atteint\n");
        return 0;
    }

    if (clientLancerAffichage(pstCtx, iSlot, cpNom) != 0) {
        clientFermerSlot(pstCtx, iSlot);
        return 0;
    }

    /* S'il y a deja un historique arrive pendant le REJ, reveiller le slot */
    isy_sem_v(pstCtx->iSemid, SEM_CLI_SLOT_BASE + iSlot);

    printf("Connexion au groupe %s realisee, lancement de l affichage\n", cpNom);
    fflush(stdout);

    return clientBoucleDialogue(pstCtx, iSlot);
}

/* Action 2 : Lister les groupes disponibles sur le serveur */
static void clientActionListerGroupes(ClientContexte *pstCtx)
{
    struct_message stReq;
    struct_message stRep;
    int iRet;
    size_t szLen;

    clientInitMsg(pstCtx, &stReq, ORDRE_LIS);
    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 0) {
        isy_trim(stRep.Texte);
        szLen = strlen(stRep.Texte);
        if (szLen == 0) {
            printf("Aucun groupe\n");
        } else {
            printf("%s\n", stRep.Texte);
        }
    } else if (iRet == 1) {
        printf("Erreur listing : %s\n", stRep.Texte);
    } else if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
    }
}

/* Action 3 : Selectionner un groupe deja rejoint pour dialoguer */
static int clientActionDialoguer(ClientContexte *pstCtx)
{
    int iSlotsActifs[MAX_AFFICHAGES];
    char cpNoms[MAX_AFFICHAGES][MAX_GROUPE_NOM];
    int iPorts[MAX_AFFICHAGES];
    int iNbActifs;
    int iK;
    int iRet;
    int iChoix;
    char cpBuf[CLIENT_INPUT_BUF];

    iNbActifs = 0;
    if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
        for (iK = 0; iK < MAX_AFFICHAGES; iK++) {
            if (pstCtx->pstShm->stSlots[iK].iActif &&
                !pstCtx->pstShm->stSlots[iK].iFermerSlot &&
                pstCtx->pstShm->stSlots[iK].iPortGroupe > 0) {
                iSlotsActifs[iNbActifs] = iK;
                isy_copier_chaine(cpNoms[iNbActifs], pstCtx->pstShm->stSlots[iK].cpGroupe,
                                  sizeof(cpNoms[iNbActifs]));
                iPorts[iNbActifs] = pstCtx->pstShm->stSlots[iK].iPortGroupe;
                iNbActifs++;
            }
        }
        isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
    }

    if (iNbActifs == 0) {
        printf("Aucun groupe rejoint\n");
        return 0;
    }

    printf("Groupes rejoints :\n");
    for (iK = 0; iK < iNbActifs; iK++) {
        printf("  %d : %s (port %d)\n", iK, cpNoms[iK], iPorts[iK]);
    }
    printf("Choix du groupe :\n");
    fflush(stdout);

    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Selection invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0') {
        printf("Selection invalide\n");
        return 0;
    }

    iChoix = -1;
    if (isdigit((unsigned char)cpBuf[0])) {
        int iIdx = atoi(cpBuf);
        if (iIdx >= 0 && iIdx < iNbActifs) {
            iChoix = iIdx;
        }
    }
    if (iChoix == -1) {
        for (iK = 0; iK < iNbActifs; iK++) {
            if (strcmp(cpNoms[iK], cpBuf) == 0) {
                iChoix = iK;
                break;
            }
        }
    }

    if (iChoix == -1) {
        printf("Groupe selectionne introuvable\n");
        return 0;
    }

    return clientBoucleDialogue(pstCtx, iSlotsActifs[iChoix]);
}

/* Action 5 : Supprimer un groupe (moderateur) */
static int clientActionSupprimerGroupe(ClientContexte *pstCtx)
{
    char cpBuf[CLIENT_INPUT_BUF];
    struct_message stReq;
    struct_message stRep;
    int iRet;
    int iSlotFermer;
    int iK;

    printf("Nom du groupe a supprimer :\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }

    clientInitMsg(pstCtx, &stReq, ORDRE_SUP);
    isy_copier_chaine(stReq.Groupe, cpBuf, sizeof(stReq.Groupe));

    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 0) {
        printf("Groupe %s supprime\n", cpBuf);
        iSlotFermer = -1;
        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            for (iK = 0; iK < MAX_AFFICHAGES; iK++) {
                if (pstCtx->pstShm->stSlots[iK].iActif &&
                    strcmp(pstCtx->pstShm->stSlots[iK].cpGroupe, cpBuf) == 0) {
                    pstCtx->pstShm->stSlots[iK].iPortGroupe = 0;
                    iSlotFermer = iK;
                    break;
                }
            }
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }
        if (iSlotFermer != -1) {
            usleep(50000);
            clientFermerSlot(pstCtx, iSlotFermer);
        }
    } else if (iRet == 1) {
        printf("Erreur suppression : %s\n", stRep.Texte);
    } else if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
    }

    return 0;
}

/* Action 6 : Quitter un groupe et fermer son AffichageISY */
static int clientActionQuitterGroupe(ClientContexte *pstCtx)
{
    char cpBuf[CLIENT_INPUT_BUF];
    struct_message stReq;
    struct_message stRep;
    int iRet;
    int iSlotFermer;
    int iK;

    printf("Nom du groupe a quitter :\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }

    clientInitMsg(pstCtx, &stReq, ORDRE_QUI);
    isy_copier_chaine(stReq.Groupe, cpBuf, sizeof(stReq.Groupe));

    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 0) {
        printf("Groupe %s quitte\n", cpBuf);
        do {
            iSlotFermer = -1;
            if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
                for (iK = 0; iK < MAX_AFFICHAGES; iK++) {
                    if (pstCtx->pstShm->stSlots[iK].iActif &&
                        strcmp(pstCtx->pstShm->stSlots[iK].cpGroupe, cpBuf) == 0) {
                        iSlotFermer = iK;
                        break;
                    }
                }
                isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
            }
            if (iSlotFermer != -1) {
                clientFermerSlot(pstCtx, iSlotFermer);
            }
        } while (iSlotFermer != -1);
    } else if (iRet == 1) {
        printf("Erreur sortie groupe : %s\n", stRep.Texte);
    } else if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
    }

    return 0;
}

/* Action 7 : Fusionner deux groupes (Issue #12) */
static int clientActionFusionnerGroupes(ClientContexte *pstCtx)
{
    char cpBuf[CLIENT_INPUT_BUF];
    char cpSrc[MAX_GROUPE_NOM];
    char cpDst[MAX_GROUPE_NOM];
    struct_message stReq;
    struct_message stRep;
    int iRet;

    printf("Nom du groupe source :\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_copier_chaine(cpSrc, cpBuf, sizeof(cpSrc));

    printf("Nom du groupe destination :\n");
    fflush(stdout);
    iRet = clientLireLigne(cpBuf, sizeof(cpBuf));
    if (iRet == -2) {
        return -2;
    }
    if (iRet != 0) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_trim(cpBuf);
    if (cpBuf[0] == '\0' || strlen(cpBuf) >= MAX_GROUPE_NOM) {
        printf("Nom de groupe invalide\n");
        return 0;
    }
    isy_copier_chaine(cpDst, cpBuf, sizeof(cpDst));

    clientInitMsg(pstCtx, &stReq, ORDRE_FUS);
    isy_copier_chaine(stReq.Groupe, cpSrc, sizeof(stReq.Groupe));
    isy_copier_chaine(stReq.Cible, cpDst, sizeof(stReq.Cible));

    iRet = clientEnvoyerEtAttendre(pstCtx, &pstCtx->stAddrServeur, &stReq, &stRep,
                                   CLIENT_REPLY_TIMEOUT_SEC);
    if (iRet == 0) {
        printf("Fusion de %s vers %s effectuee\n", cpSrc, cpDst);
    } else if (iRet == 1) {
        printf("Erreur fusion : %s\n", stRep.Texte);
    } else if (iRet == -2) {
        printf("Serveur injoignable (timeout)\n");
    }

    return 0;
}

/* Arret propre du client : DEC, fermeture des AffichageISY, kill/wait recepteur, IPC_RMID */
static void clientNettoyerEtQuitter(ClientContexte *pstCtx, int iEnvoyerDec)
{
    struct_message stDec;
    struct_message stRep;
    pid_t iPidsAff[MAX_AFFICHAGES];
    int iSlotsActifs[MAX_AFFICHAGES];
    int iSlot;
    int iStatus;
    int iAttenteOsa;

    printf("Demande de deconnexion du groupe\n");
    fflush(stdout);

    if (iEnvoyerDec && pstCtx->iSock >= 0) {
        clientInitMsg(pstCtx, &stDec, ORDRE_DEC);
        isy_envoyer_udp(pstCtx->iSock, &stDec, &pstCtx->stAddrServeur);
        if (pstCtx->iPipeReadFd >= 0 && pstCtx->iPidRecepteur > 0 && !g_iStop) {
            clientPipeLire(pstCtx->iPipeReadFd, &stRep, 1);
        }
    }

    printf("Attente de fermeture de l affichage\n");
    fflush(stdout);

    memset(iPidsAff, 0, sizeof(iPidsAff));
    memset(iSlotsActifs, 0, sizeof(iSlotsActifs));
    iAttenteOsa = 0;

    if (pstCtx->pstShm != NULL && pstCtx->iSemid >= 0) {
        if (isy_sem_p(pstCtx->iSemid, SEM_CLI_MUTEX) != -1) {
            pstCtx->pstShm->iClientArret = 1;
            for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
                if (pstCtx->pstShm->stSlots[iSlot].iActif) {
                    pstCtx->pstShm->stSlots[iSlot].iFermerSlot = 1;
                    iSlotsActifs[iSlot] = 1;
                    iPidsAff[iSlot] = pstCtx->pstShm->stSlots[iSlot].iPidAffichage;
                    if (iPidsAff[iSlot] == 0) {
                        iAttenteOsa = 1;
                    }
                }
            }
            isy_sem_v(pstCtx->iSemid, SEM_CLI_MUTEX);
        }

        for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
            if (iSlotsActifs[iSlot]) {
                isy_sem_v(pstCtx->iSemid, SEM_CLI_SLOT_BASE + iSlot);
            }
        }
    }

    for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
        if (iPidsAff[iSlot] > 0) {
            while (waitpid(iPidsAff[iSlot], &iStatus, 0) == -1 && errno == EINTR) {
            }
        }
    }
    if (iAttenteOsa) {
        usleep(100000);
    }

    if (pstCtx->iPipeReadFd >= 0) {
        close(pstCtx->iPipeReadFd);
        pstCtx->iPipeReadFd = -1;
    }

    if (pstCtx->iDisplayReadFd >= 0) {
        close(pstCtx->iDisplayReadFd);
        pstCtx->iDisplayReadFd = -1;
    }

    if (pstCtx->iPidRecepteur > 0) {
        kill(pstCtx->iPidRecepteur, SIGTERM);
        while (waitpid(pstCtx->iPidRecepteur, &iStatus, 0) == -1 && errno == EINTR) {
        }
        pstCtx->iPidRecepteur = -1;
    }

    if (pstCtx->iSock >= 0) {
        close(pstCtx->iSock);
        pstCtx->iSock = -1;
    }

    if (pstCtx->pstShm != NULL) {
        if (shmdt(pstCtx->pstShm) == -1) {
            perror("Erreur shmdt SHM_Client");
        }
        pstCtx->pstShm = NULL;
    }

    if (pstCtx->iShmid >= 0) {
        if (shmctl(pstCtx->iShmid, IPC_RMID, NULL) == -1) {
            perror("Erreur shmctl IPC_RMID SHM_Client");
        }
        pstCtx->iShmid = -1;
    }

    if (pstCtx->iSemid >= 0) {
        if (semctl(pstCtx->iSemid, 0, IPC_RMID) == -1) {
            perror("Erreur semctl IPC_RMID sem_cli");
        }
        pstCtx->iSemid = -1;
    }

    printf("Affichage clos\n");
    printf("Fin du programme\n");
    fflush(stdout);
}

/* Affiche le menu principal conforme a l'enonce */
static void clientAfficherMenu(void)
{
    printf("Choix des commandes :\n");
    printf("  0 Creation de groupe\n");
    printf("  1 Rejoindre un groupe\n");
    printf("  2 Lister les groupes\n");
    printf("  3 Dialoguer sur un groupe\n");
    printf("  4 Quitter\n");
    printf("  5 Supprimer un groupe\n");
    printf("  6 Quitter un groupe\n");
    printf("  7 Fusionner deux groupes\n");
    printf("  Choix :\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *cpFichierConf;
    ClientContexte stCtx;
    struct sockaddr_in stAddrClient;
    socklen_t iAddrLen;
    int iReplyPipe[2];
    int iDisplayPipe[2];
    int iFlags;
    int iSlot;
    int iRet;
    char cpChoix[CLIENT_INPUT_BUF];

    memset(&stCtx, 0, sizeof(stCtx));
    stCtx.iSock = -1;
    stCtx.iShmid = -1;
    stCtx.iSemid = -1;
    stCtx.pstShm = NULL;
    stCtx.iPipeReadFd = -1;
    stCtx.iDisplayReadFd = -1;
    stCtx.iPidRecepteur = -1;

    cpFichierConf = "config/client.conf";
    if (argc > 1) {
        cpFichierConf = argv[1];
    } else if (access(cpFichierConf, F_OK) != 0 && access("client.conf", F_OK) == 0) {
        cpFichierConf = "client.conf";
    }

    clientResoudreExeAffichage(argv[0], stCtx.cpExeAffichage, sizeof(stCtx.cpExeAffichage));

    if (isy_lire_conf_client(cpFichierConf, &stCtx.stConf) != 0) {
        exit(1);
    }

    printf("Lecture du fichier de configuration OK, utilisateur %s\n", stCtx.stConf.cpLogin);
    fflush(stdout);

    stCtx.iSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (stCtx.iSock == -1) {
        perror("Erreur socket UDP client");
        exit(1);
    }

    memset(&stAddrClient, 0, sizeof(stAddrClient));
    stAddrClient.sin_family = AF_INET;
    stAddrClient.sin_port = htons((uint16_t)stCtx.stConf.iClientPort);
    if (strcmp(stCtx.stConf.cpClientIp, "0.0.0.0") == 0 || stCtx.stConf.cpClientIp[0] == '\0') {
        stAddrClient.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, stCtx.stConf.cpClientIp, &stAddrClient.sin_addr) <= 0) {
        fprintf(stderr, "Adresse IP client invalide : %s\n", stCtx.stConf.cpClientIp);
        close(stCtx.iSock);
        exit(1);
    }

    if (bind(stCtx.iSock, (struct sockaddr *)&stAddrClient, sizeof(stAddrClient)) == -1) {
        perror("Erreur bind socket client");
        close(stCtx.iSock);
        exit(1);
    }

    iAddrLen = (socklen_t)sizeof(stAddrClient);
    if (getsockname(stCtx.iSock, (struct sockaddr *)&stAddrClient, &iAddrLen) == 0) {
        stCtx.stConf.iClientPort = ntohs(stAddrClient.sin_port);
    }

    memset(&stCtx.stAddrServeur, 0, sizeof(stCtx.stAddrServeur));
    stCtx.stAddrServeur.sin_family = AF_INET;
    stCtx.stAddrServeur.sin_port = htons((uint16_t)stCtx.stConf.iServerPort);
    if (inet_pton(AF_INET, stCtx.stConf.cpServerIp, &stCtx.stAddrServeur.sin_addr) <= 0) {
        fprintf(stderr, "Adresse IP serveur invalide : %s\n", stCtx.stConf.cpServerIp);
        close(stCtx.iSock);
        exit(1);
    }

    stCtx.iShmid = shmget(IPC_PRIVATE, sizeof(SHM_Client), IPC_CREAT | 0600);
    if (stCtx.iShmid == -1) {
        perror("Erreur shmget SHM_Client");
        close(stCtx.iSock);
        exit(1);
    }

    stCtx.pstShm = (SHM_Client *)shmat(stCtx.iShmid, NULL, 0);
    if (stCtx.pstShm == (void *)-1) {
        perror("Erreur shmat SHM_Client");
        stCtx.pstShm = NULL;
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    memset(stCtx.pstShm, 0, sizeof(SHM_Client));
    stCtx.pstShm->ulNextSeq = 1;
    isy_copier_chaine(stCtx.pstShm->cpIpClient, stCtx.stConf.cpClientIp,
                      sizeof(stCtx.pstShm->cpIpClient));
    stCtx.pstShm->iPortClient = stCtx.stConf.iClientPort;
    isy_copier_chaine(stCtx.pstShm->cpNomClient, stCtx.stConf.cpLogin,
                      sizeof(stCtx.pstShm->cpNomClient));

    stCtx.iSemid = semget(IPC_PRIVATE, NB_SEM_CLI, IPC_CREAT | 0600);
    if (stCtx.iSemid == -1) {
        perror("Erreur semget sem_cli");
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    if (isy_sem_setval(stCtx.iSemid, SEM_CLI_MUTEX, 1) == -1) {
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }
    for (iSlot = 0; iSlot < MAX_AFFICHAGES; iSlot++) {
        if (isy_sem_setval(stCtx.iSemid, SEM_CLI_SLOT_BASE + iSlot, 0) == -1) {
            semctl(stCtx.iSemid, 0, IPC_RMID);
            shmdt(stCtx.pstShm);
            shmctl(stCtx.iShmid, IPC_RMID, NULL);
            close(stCtx.iSock);
            exit(1);
        }
    }

    if (isy_installer_signal(SIGINT, gestionnaireSignal, 0) == -1 ||
        isy_installer_signal(SIGTERM, gestionnaireSignal, 0) == -1) {
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    if (pipe(iReplyPipe) == -1) {
        perror("Erreur pipe client");
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    if (pipe(iDisplayPipe) == -1) {
        perror("Erreur pipe affichage client");
        close(iReplyPipe[0]);
        close(iReplyPipe[1]);
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    iFlags = fcntl(iDisplayPipe[1], F_GETFL, 0);
    if (iFlags == -1 || fcntl(iDisplayPipe[1], F_SETFL, iFlags | O_NONBLOCK) == -1) {
        perror("Erreur fcntl O_NONBLOCK pipe affichage");
        close(iDisplayPipe[0]);
        close(iDisplayPipe[1]);
        close(iReplyPipe[0]);
        close(iReplyPipe[1]);
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    fflush(stdout);
    stCtx.iPidRecepteur = fork();
    if (stCtx.iPidRecepteur == -1) {
        perror("Erreur fork recepteur UDP");
        close(iDisplayPipe[0]);
        close(iDisplayPipe[1]);
        close(iReplyPipe[0]);
        close(iReplyPipe[1]);
        semctl(stCtx.iSemid, 0, IPC_RMID);
        shmdt(stCtx.pstShm);
        shmctl(stCtx.iShmid, IPC_RMID, NULL);
        close(stCtx.iSock);
        exit(1);
    }

    if (stCtx.iPidRecepteur == 0) {
        close(iReplyPipe[0]);
        close(iDisplayPipe[0]);
        isy_installer_signal(SIGINT, gestionnaireSignal, 0);
        isy_installer_signal(SIGTERM, gestionnaireSignal, 0);
        isy_installer_signal(SIGPIPE, SIG_IGN, 0);

        boucleRecepteurUdp(stCtx.iSock, iReplyPipe[1], iDisplayPipe[1],
                           stCtx.iSemid, stCtx.pstShm);

        close(iReplyPipe[1]);
        close(iDisplayPipe[1]);
        close(stCtx.iSock);
        shmdt(stCtx.pstShm);
        exit(0);
    }

    close(iReplyPipe[1]);
    close(iDisplayPipe[1]);
    stCtx.iPipeReadFd = iReplyPipe[0];
    stCtx.iDisplayReadFd = iDisplayPipe[0];

    if (clientAuthentifier(&stCtx) != 0) {
        clientNettoyerEtQuitter(&stCtx, 0);
        exit(1);
    }

    while (!g_iStop) {
        clientDrainerDisplayPipe(stCtx.iDisplayReadFd);
        clientAfficherMenu();
        iRet = clientLireLigneMenu(stCtx.iDisplayReadFd, cpChoix, sizeof(cpChoix));
        if (iRet == -2) {
            break;
        }
        if (iRet == -1) {
            continue;
        }
        if (iRet == 1) {
            printf("Choix invalide\n");
            continue;
        }
        isy_trim(cpChoix);
        if (cpChoix[0] == '\0') {
            continue;
        }

        if (strcmp(cpChoix, "0") == 0) {
            if (clientActionCreerGroupe(&stCtx) == -2) {
                break;
            }
        } else if (strcmp(cpChoix, "1") == 0) {
            if (clientActionRejoindreGroupe(&stCtx) == -2) {
                break;
            }
        } else if (strcmp(cpChoix, "2") == 0) {
            clientActionListerGroupes(&stCtx);
        } else if (strcmp(cpChoix, "3") == 0) {
            if (clientActionDialoguer(&stCtx) == -2) {
                break;
            }
        } else if (strcmp(cpChoix, "4") == 0) {
            break;
        } else if (strcmp(cpChoix, "5") == 0) {
            if (clientActionSupprimerGroupe(&stCtx) == -2) {
                break;
            }
        } else if (strcmp(cpChoix, "6") == 0) {
            if (clientActionQuitterGroupe(&stCtx) == -2) {
                break;
            }
        } else if (strcmp(cpChoix, "7") == 0) {
            if (clientActionFusionnerGroupes(&stCtx) == -2) {
                break;
            }
        } else {
            printf("Choix invalide\n");
        }
    }

    clientNettoyerEtQuitter(&stCtx, 1);
    return 0;
}
