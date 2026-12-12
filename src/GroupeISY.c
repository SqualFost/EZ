#include "../include/Commun.h"

#define MAX_ENVOIS_ACTION (2 * MAX_MEMBRES_GRP + MAX_HISTORIQUE)
#define SELECT_TIMEOUT_US 200000

typedef struct {
    struct sockaddr_in stAddr;
    struct_message     stMsg;
} EnvoiUDP;

/* Drapeau global positionne par le gestionnaire SIGINT / SIGTERM */
static volatile sig_atomic_t g_iStop = 0;

static void gerer_signal(int iSig)
{
    (void)iSig;
    g_iStop = 1;
}

/* Construit une adresse UDP IPv4 a partir d'une IP texte et d'un port */
static void construire_addr_udp(const char *cpIp, int iPort, struct sockaddr_in *pstAddr)
{
    memset(pstAddr, 0, sizeof(*pstAddr));
    pstAddr->sin_family = AF_INET;
    pstAddr->sin_port = htons((uint16_t)iPort);
    if (cpIp == NULL || cpIp[0] == '\0' ||
        inet_pton(AF_INET, cpIp, &pstAddr->sin_addr) <= 0) {
        pstAddr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
}

/* Retourne 1 si cpNom figure dans la liste des bannis du groupe, 0 sinon */
static int est_membre_banni(const GroupeSHM *pstGrp, const char *cpNom)
{
    int i;
    int iNbBannis;

    if (pstGrp == NULL || cpNom == NULL || cpNom[0] == '\0') {
        return 0;
    }

    iNbBannis = pstGrp->iNbBannis;
    if (iNbBannis > MAX_BANNIS_GRP) {
        iNbBannis = MAX_BANNIS_GRP;
    }

    for (i = 0; i < iNbBannis; i++) {
        if (strcmp(pstGrp->cpBannis[i], cpNom) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Retourne l'indice d'un membre actif dans stMembres, ou -1 si absent */
static int trouver_membre(const GroupeSHM *pstGrp, const char *cpNom)
{
    int i;

    if (pstGrp == NULL || cpNom == NULL || cpNom[0] == '\0') {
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

/* Ajoute une entree dans le tampon circulaire stHistorique (sous SEM_SRV_MUTEX) */
static void ajouter_historique(GroupeSHM *pstGrp, const char *cpEmetteur,
                               const char *cpTexte, int iEstAction)
{
    int iWriteIdx;

    if (pstGrp == NULL) {
        return;
    }

    iWriteIdx = pstGrp->iHistIndex;
    if (iWriteIdx < 0 || iWriteIdx >= MAX_HISTORIQUE) {
        iWriteIdx = 0;
    }

    isy_copier_chaine(pstGrp->stHistorique[iWriteIdx].cpEmetteur, cpEmetteur, MAX_NOM);
    isy_copier_chaine(pstGrp->stHistorique[iWriteIdx].cpTexte, cpTexte, MAX_TEXTE);
    pstGrp->stHistorique[iWriteIdx].tHorodatage = time(NULL);
    pstGrp->stHistorique[iWriteIdx].iEstAction = iEstAction;

    pstGrp->iHistIndex = (iWriteIdx + 1) % MAX_HISTORIQUE;
    if (pstGrp->iHistCount < MAX_HISTORIQUE) {
        pstGrp->iHistCount++;
    }
}

/* Retire cpNom de stMembres et recalcule iNbParticipants (sous SEM_SRV_MUTEX) */
static void supprimer_membre_shm(GroupeSHM *pstGrp, const char *cpNom)
{
    int i;
    int iCount;

    if (pstGrp == NULL || cpNom == NULL) {
        return;
    }

    iCount = 0;
    for (i = 0; i < MAX_MEMBRES_GRP; i++) {
        if (pstGrp->stMembres[i].iActif) {
            if (strcmp(pstGrp->stMembres[i].cpNom, cpNom) == 0) {
                memset(&pstGrp->stMembres[i], 0, sizeof(pstGrp->stMembres[i]));
            } else {
                iCount++;
            }
        }
    }
    pstGrp->iNbParticipants = iCount;
}

/* Enfile une notification ORDRE_NOT dans la liste des envois differes */
static void ajouter_envoi_notif(EnvoiUDP *pstEnvois, int *piNbEnvois,
                                const char *cpIp, int iPort,
                                const char *cpGroupe, const char *cpEmetteur,
                                const char *cpTexte)
{
    EnvoiUDP *pstItem;

    if (*piNbEnvois >= MAX_ENVOIS_ACTION || iPort <= 0) {
        return;
    }

    pstItem = &pstEnvois[*piNbEnvois];
    memset(pstItem, 0, sizeof(*pstItem));
    construire_addr_udp(cpIp, iPort, &pstItem->stAddr);
    isy_copier_chaine(pstItem->stMsg.Ordre, ORDRE_NOT, sizeof(pstItem->stMsg.Ordre));
    isy_copier_chaine(pstItem->stMsg.Groupe, cpGroupe, sizeof(pstItem->stMsg.Groupe));
    isy_copier_chaine(pstItem->stMsg.Emetteur, cpEmetteur, sizeof(pstItem->stMsg.Emetteur));
    isy_copier_chaine(pstItem->stMsg.Texte, cpTexte, sizeof(pstItem->stMsg.Texte));
    (*piNbEnvois)++;
}

/* Envoie une reponse ORDRE_ERR au client */
static void envoyer_erreur(int iSock, const struct sockaddr_in *pstDest,
                           const char *cpGroupe, int iCode, const char *cpTexte)
{
    struct_message stErr;

    memset(&stErr, 0, sizeof(stErr));
    isy_copier_chaine(stErr.Ordre, ORDRE_ERR, sizeof(stErr.Ordre));
    isy_copier_chaine(stErr.Groupe, cpGroupe, sizeof(stErr.Groupe));
    stErr.iCodeRetour = iCode;
    isy_copier_chaine(stErr.Texte, cpTexte, sizeof(stErr.Texte));
    isy_envoyer_udp(iSock, &stErr, pstDest);
}

/* Verrouille SEM_SRV_MUTEX et verifie que pstMsg->Emetteur est membre actif non banni.
 * Retourne 0 avec mutex verrouille si autorise, -1 (mutex libere + ERR envoyee) sinon. */
static int verrouiller_et_verifier_membre(int iSemid, SHM_SRV *pstShm, int iSlot,
                                          int iSock, const struct_message *pstMsg,
                                          const struct sockaddr_in *pstClientAddr,
                                          char *cpNomGroupe, size_t szNomGroupe)
{
    GroupeSHM *pstGrp;
    int        iBanni;
    int        iIdxMembre;

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        perror("Erreur semop P SEM_SRV_MUTEX");
        return -1;
    }

    pstGrp = &pstShm->stGroupes[iSlot];
    isy_copier_chaine(cpNomGroupe, pstGrp->cpNom, szNomGroupe);
    iBanni = est_membre_banni(pstGrp, pstMsg->Emetteur);
    iIdxMembre = trouver_membre(pstGrp, pstMsg->Emetteur);

    if (iBanni || iIdxMembre == -1) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        envoyer_erreur(iSock, pstClientAddr, cpNomGroupe,
                       iBanni ? ISY_ERR_BANNI : ISY_ERR_DROITS,
                       iBanni ? "Vous etes banni de ce groupe"
                              : "Vous n etes pas membre de ce groupe");
        return -1;
    }

    return 0;
}

/* Depile et execute les actions pendantes dans SHM_SRV pour ce groupe */
static int traiter_actions_shm(int iSemid, SHM_SRV *pstShm, int iSlot,
                               int iSock, int *piDoitQuitter)
{
    GroupeSHM      *pstGrp;
    ActionGroupe    stAct;
    EnvoiUDP        stEnvois[MAX_ENVOIS_ACTION];
    char            cpBuf[256];
    char            cpNotif[MAX_TEXTE];
    int             iNbEnvois;
    int             iArretApresEnvoi;
    int             i;
    int             iStart;
    int             iHistIdx;
    int             iCibleTrouvee;

    while (!g_iStop) {
        iNbEnvois = 0;
        iArretApresEnvoi = 0;

        if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop P SEM_SRV_MUTEX");
            return -1;
        }

        pstGrp = &pstShm->stGroupes[iSlot];

        if (pstGrp->iNbActions <= 0) {
            if (pstShm->iServeurArret || pstGrp->iArretDemande || !pstGrp->iActif) {
                *piDoitQuitter = 1;
            }
            if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
                perror("Erreur semop V SEM_SRV_MUTEX");
                return -1;
            }
            break;
        }

        if (pstGrp->iNbActions > MAX_ACTIONS_GRP) {
            pstGrp->iNbActions = MAX_ACTIONS_GRP;
        }

        /* Depiler la premiere action en FIFO */
        stAct = pstGrp->stActions[0];
        for (i = 1; i < pstGrp->iNbActions; i++) {
            pstGrp->stActions[i - 1] = pstGrp->stActions[i];
        }
        pstGrp->iNbActions--;
        memset(&pstGrp->stActions[pstGrp->iNbActions], 0, sizeof(ActionGroupe));

        switch (stAct.eType) {
            case ACT_REJ_HISTORIQUE:
                if (stAct.cpIp[0] != '\0' && stAct.iPort > 0 && pstGrp->iHistCount > 0) {
                    if (pstGrp->iHistCount > MAX_HISTORIQUE) {
                        pstGrp->iHistCount = MAX_HISTORIQUE;
                    }
                    iStart = (pstGrp->iHistIndex - pstGrp->iHistCount + MAX_HISTORIQUE) % MAX_HISTORIQUE;
                    for (i = 0; i < pstGrp->iHistCount && iNbEnvois < MAX_ENVOIS_ACTION; i++) {
                        iHistIdx = (iStart + i) % MAX_HISTORIQUE;
                        memset(&stEnvois[iNbEnvois], 0, sizeof(EnvoiUDP));
                        construire_addr_udp(stAct.cpIp, stAct.iPort, &stEnvois[iNbEnvois].stAddr);
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Ordre, ORDRE_HIS,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Ordre));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Groupe, pstGrp->cpNom,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Groupe));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Emetteur,
                                          pstGrp->stHistorique[iHistIdx].cpEmetteur,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Emetteur));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Texte,
                                          pstGrp->stHistorique[iHistIdx].cpTexte,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Texte));
                        stEnvois[iNbEnvois].stMsg.iCodeRetour = pstGrp->stHistorique[iHistIdx].iEstAction;
                        stEnvois[iNbEnvois].stMsg.iPort = pstGrp->iPort;
                        iNbEnvois++;
                    }
                }
                break;

            case ACT_EXCLURE:
                snprintf(cpBuf, sizeof(cpBuf),
                         "Action de %s : Membre %s supprime du groupe %s",
                         stAct.cpAuteur, stAct.cpCible, pstGrp->cpNom);
                isy_copier_chaine(cpNotif, cpBuf, sizeof(cpNotif));
                ajouter_historique(pstGrp, stAct.cpAuteur, cpNotif, 1);

                iCibleTrouvee = 0;
                for (i = 0; i < MAX_MEMBRES_GRP; i++) {
                    if (pstGrp->stMembres[i].iActif && pstGrp->stMembres[i].iPort > 0) {
                        if (strcmp(pstGrp->stMembres[i].cpNom, stAct.cpCible) == 0) {
                            iCibleTrouvee = 1;
                        }
                        ajouter_envoi_notif(stEnvois, &iNbEnvois,
                                            pstGrp->stMembres[i].cpIp,
                                            pstGrp->stMembres[i].iPort,
                                            pstGrp->cpNom, stAct.cpAuteur, cpNotif);
                    }
                }
                if (!iCibleTrouvee && stAct.cpIp[0] != '\0' && stAct.iPort > 0) {
                    ajouter_envoi_notif(stEnvois, &iNbEnvois,
                                        stAct.cpIp, stAct.iPort,
                                        pstGrp->cpNom, stAct.cpAuteur, cpNotif);
                }

                supprimer_membre_shm(pstGrp, stAct.cpCible);
                break;

            case ACT_SUPPRIMER:
                snprintf(cpBuf, sizeof(cpBuf),
                         "Action de %s : Groupe %s supprime",
                         stAct.cpAuteur, pstGrp->cpNom);
                isy_copier_chaine(cpNotif, cpBuf, sizeof(cpNotif));

                for (i = 0; i < MAX_MEMBRES_GRP; i++) {
                    if (pstGrp->stMembres[i].iActif && pstGrp->stMembres[i].iPort > 0) {
                        ajouter_envoi_notif(stEnvois, &iNbEnvois,
                                            pstGrp->stMembres[i].cpIp,
                                            pstGrp->stMembres[i].iPort,
                                            pstGrp->cpNom, stAct.cpAuteur, cpNotif);
                    }
                }
                pstGrp->iActif = 0;
                iArretApresEnvoi = 1;
                break;

            case ACT_FUSIONNER:
                snprintf(cpBuf, sizeof(cpBuf),
                         "Action de %s : Groupe %s fusionne vers %s",
                         stAct.cpAuteur, pstGrp->cpNom, stAct.cpDestGroupe);
                isy_copier_chaine(cpNotif, cpBuf, sizeof(cpNotif));

                for (i = 0; i < MAX_MEMBRES_GRP && iNbEnvois + 1 < MAX_ENVOIS_ACTION; i++) {
                    if (pstGrp->stMembres[i].iActif && pstGrp->stMembres[i].iPort > 0) {
                        /* 1. Notification de fusion */
                        ajouter_envoi_notif(stEnvois, &iNbEnvois,
                                            pstGrp->stMembres[i].cpIp,
                                            pstGrp->stMembres[i].iPort,
                                            pstGrp->cpNom, stAct.cpAuteur, cpNotif);

                        /* 2. Redirection vers le groupe destination */
                        memset(&stEnvois[iNbEnvois], 0, sizeof(EnvoiUDP));
                        stEnvois[iNbEnvois].stAddr = stEnvois[iNbEnvois - 1].stAddr;
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Ordre, ORDRE_RED,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Ordre));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Groupe, pstGrp->cpNom,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Groupe));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Cible, stAct.cpDestGroupe,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Cible));
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Emetteur, stAct.cpCible,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Emetteur));
                        stEnvois[iNbEnvois].stMsg.iPort = stAct.iPort;
                        isy_copier_chaine(stEnvois[iNbEnvois].stMsg.Texte, cpNotif,
                                          sizeof(stEnvois[iNbEnvois].stMsg.Texte));
                        iNbEnvois++;
                    }
                }
                pstGrp->iActif = 0;
                iArretApresEnvoi = 1;
                break;

            default:
                break;
        }

        if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop V SEM_SRV_MUTEX");
            return -1;
        }

        for (i = 0; i < iNbEnvois; i++) {
            isy_envoyer_udp(iSock, &stEnvois[i].stMsg, &stEnvois[i].stAddr);
        }

        if (iArretApresEnvoi) {
            *piDoitQuitter = 1;
            break;
        }
    }

    return 0;
}

/* Traite un datagramme UDP recu sur le port du groupe */
static void traiter_message_udp(int iSemid, SHM_SRV *pstShm, int iSlot, int iSock,
                                const struct_message *pstMsg,
                                const struct sockaddr_in *pstClientAddr)
{
    GroupeSHM          *pstGrp;
    MembreGroupe        stTargets[MAX_MEMBRES_GRP];
    struct_message      stOut;
    struct sockaddr_in  stDest;
    char                cpNomGroupe[MAX_GROUPE_NOM];
    char                cpModerateur[MAX_NOM];
    char                cpStatsBuf[256];
    char                cpListe[MAX_TEXTE];
    int                 iTargetCount;
    int                 iIdxCible;
    int                 iNbParticipants;
    int                 iMaxMembres;
    int                 iNbMessages;
    int                 iPortGroupe;
    int                 i;
    size_t              szUsed;
    size_t              szNomLen;
    size_t              szSep;

    if (strcmp(pstMsg->Ordre, ORDRE_MES) == 0) {
        if (pstMsg->Texte[0] == '\0') {
            envoyer_erreur(iSock, pstClientAddr, pstMsg->Groupe,
                           ISY_ERR_INCONNU, "Message vide");
            return;
        }

        if (verrouiller_et_verifier_membre(iSemid, pstShm, iSlot, iSock, pstMsg,
                                           pstClientAddr, cpNomGroupe,
                                           sizeof(cpNomGroupe)) == -1) {
            return;
        }

        pstGrp = &pstShm->stGroupes[iSlot];
        ajouter_historique(pstGrp, pstMsg->Emetteur, pstMsg->Texte, 0);
        pstGrp->iNbMessages++;

        iTargetCount = 0;
        for (i = 0; i < MAX_MEMBRES_GRP; i++) {
            if (pstGrp->stMembres[i].iActif && pstGrp->stMembres[i].iPort > 0) {
                stTargets[iTargetCount++] = pstGrp->stMembres[i];
            }
        }

        if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop V SEM_SRV_MUTEX");
            return;
        }

        printf("Reception Message %s : %s\n", pstMsg->Emetteur, pstMsg->Texte);

        memset(&stOut, 0, sizeof(stOut));
        isy_copier_chaine(stOut.Ordre, ORDRE_MES, sizeof(stOut.Ordre));
        isy_copier_chaine(stOut.Groupe, cpNomGroupe, sizeof(stOut.Groupe));
        isy_copier_chaine(stOut.Emetteur, pstMsg->Emetteur, sizeof(stOut.Emetteur));
        isy_copier_chaine(stOut.Texte, pstMsg->Texte, sizeof(stOut.Texte));

        for (i = 0; i < iTargetCount; i++) {
            construire_addr_udp(stTargets[i].cpIp, stTargets[i].iPort, &stDest);
            isy_envoyer_udp(iSock, &stOut, &stDest);
        }

        printf("Redistribution message a ");
        for (i = 0; i < iTargetCount; i++) {
            if (i > 0) {
                printf(", ");
            }
            printf("%s", stTargets[i].cpNom);
        }
        printf("\n");
        fflush(stdout);
        return;
    }

    if (strcmp(pstMsg->Ordre, ORDRE_LST) == 0) {
        if (verrouiller_et_verifier_membre(iSemid, pstShm, iSlot, iSock, pstMsg,
                                           pstClientAddr, cpNomGroupe,
                                           sizeof(cpNomGroupe)) == -1) {
            return;
        }

        pstGrp = &pstShm->stGroupes[iSlot];
        szUsed = 0;
        cpListe[0] = '\0';
        iNbParticipants = 0;
        for (i = 0; i < MAX_MEMBRES_GRP; i++) {
            if (pstGrp->stMembres[i].iActif) {
                iNbParticipants++;
                szNomLen = strlen(pstGrp->stMembres[i].cpNom);
                szSep = (szUsed > 0) ? 1 : 0;
                if (szUsed + szSep + szNomLen < sizeof(cpListe)) {
                    if (szSep > 0) {
                        cpListe[szUsed++] = '\n';
                    }
                    memcpy(cpListe + szUsed, pstGrp->stMembres[i].cpNom, szNomLen);
                    szUsed += szNomLen;
                    cpListe[szUsed] = '\0';
                }
            }
        }

        if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop V SEM_SRV_MUTEX");
            return;
        }

        memset(&stOut, 0, sizeof(stOut));
        isy_copier_chaine(stOut.Ordre, ORDRE_ACK, sizeof(stOut.Ordre));
        isy_copier_chaine(stOut.Groupe, cpNomGroupe, sizeof(stOut.Groupe));
        isy_copier_chaine(stOut.Texte, cpListe, sizeof(stOut.Texte));
        stOut.iNbParticipants = iNbParticipants;
        stOut.iCodeRetour = ISY_OK;
        isy_envoyer_udp(iSock, &stOut, pstClientAddr);
        return;
    }

    if (strcmp(pstMsg->Ordre, ORDRE_STA) == 0) {
        if (verrouiller_et_verifier_membre(iSemid, pstShm, iSlot, iSock, pstMsg,
                                           pstClientAddr, cpNomGroupe,
                                           sizeof(cpNomGroupe)) == -1) {
            return;
        }

        pstGrp = &pstShm->stGroupes[iSlot];
        iNbParticipants = pstGrp->iNbParticipants;
        iMaxMembres = pstGrp->iMaxMembres;
        iNbMessages = pstGrp->iNbMessages;
        iPortGroupe = pstGrp->iPort;
        isy_copier_chaine(cpModerateur, pstGrp->cpModerateur, sizeof(cpModerateur));

        if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop V SEM_SRV_MUTEX");
            return;
        }

        snprintf(cpStatsBuf, sizeof(cpStatsBuf),
                 "Groupe %s | Mod: %s | Port: %d | Membres: %d/%d | Msg: %d",
                 cpNomGroupe, cpModerateur, iPortGroupe,
                 iNbParticipants, iMaxMembres, iNbMessages);

        memset(&stOut, 0, sizeof(stOut));
        isy_copier_chaine(stOut.Ordre, ORDRE_ACK, sizeof(stOut.Ordre));
        isy_copier_chaine(stOut.Groupe, cpNomGroupe, sizeof(stOut.Groupe));
        isy_copier_chaine(stOut.Emetteur, cpModerateur, sizeof(stOut.Emetteur));
        isy_copier_chaine(stOut.Texte, cpStatsBuf, sizeof(stOut.Texte));
        stOut.iNbParticipants = iNbParticipants;
        stOut.iMaxMembres = iMaxMembres;
        stOut.iNbMessages = iNbMessages;
        stOut.iPort = iPortGroupe;
        stOut.iCodeRetour = ISY_OK;
        isy_envoyer_udp(iSock, &stOut, pstClientAddr);
        return;
    }

    if (strcmp(pstMsg->Ordre, ORDRE_PRV) == 0) {
        if (pstMsg->Cible[0] == '\0' || pstMsg->Texte[0] == '\0') {
            envoyer_erreur(iSock, pstClientAddr, pstMsg->Groupe,
                           ISY_ERR_INCONNU, "Destinataire ou message prive vide");
            return;
        }

        if (verrouiller_et_verifier_membre(iSemid, pstShm, iSlot, iSock, pstMsg,
                                           pstClientAddr, cpNomGroupe,
                                           sizeof(cpNomGroupe)) == -1) {
            return;
        }

        pstGrp = &pstShm->stGroupes[iSlot];
        iIdxCible = trouver_membre(pstGrp, pstMsg->Cible);
        if (iIdxCible == -1 || pstGrp->stMembres[iIdxCible].iPort <= 0) {
            isy_sem_v(iSemid, SEM_SRV_MUTEX);
            envoyer_erreur(iSock, pstClientAddr, cpNomGroupe,
                           ISY_ERR_INTROUVABLE, "Membre cible introuvable");
            return;
        }

        stTargets[0] = pstGrp->stMembres[iIdxCible];

        if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
            perror("Erreur semop V SEM_SRV_MUTEX");
            return;
        }

        /* Envoi du message prive uniquement a la cible */
        memset(&stOut, 0, sizeof(stOut));
        isy_copier_chaine(stOut.Ordre, ORDRE_PRV, sizeof(stOut.Ordre));
        isy_copier_chaine(stOut.Groupe, cpNomGroupe, sizeof(stOut.Groupe));
        isy_copier_chaine(stOut.Emetteur, pstMsg->Emetteur, sizeof(stOut.Emetteur));
        isy_copier_chaine(stOut.Cible, stTargets[0].cpNom, sizeof(stOut.Cible));
        isy_copier_chaine(stOut.Texte, pstMsg->Texte, sizeof(stOut.Texte));
        construire_addr_udp(stTargets[0].cpIp, stTargets[0].iPort, &stDest);
        isy_envoyer_udp(iSock, &stOut, &stDest);

        /* Acquittement positif vers l'emetteur */
        memset(&stOut, 0, sizeof(stOut));
        isy_copier_chaine(stOut.Ordre, ORDRE_ACK, sizeof(stOut.Ordre));
        isy_copier_chaine(stOut.Groupe, cpNomGroupe, sizeof(stOut.Groupe));
        isy_copier_chaine(stOut.Cible, stTargets[0].cpNom, sizeof(stOut.Cible));
        isy_copier_chaine(stOut.Texte, "Message prive envoye", sizeof(stOut.Texte));
        stOut.iCodeRetour = ISY_OK;
        isy_envoyer_udp(iSock, &stOut, pstClientAddr);
        return;
    }

    envoyer_erreur(iSock, pstClientAddr, pstMsg->Groupe,
                   ISY_ERR_INCONNU, "Ordre inconnu");
}

int main(int argc, char **argv)
{
    int                iShmid;
    int                iSemid;
    int                iSlot;
    SHM_SRV           *pstShm;
    int                iPort;
    char               cpNomGroupe[MAX_GROUPE_NOM];
    char               cpModerateur[MAX_NOM];
    int                iSock;
    int                iOpt;
    struct sockaddr_in stAddr;
    struct sockaddr_in stClientAddr;
    struct_message     stMsg;
    fd_set             stReadFds;
    struct timeval     stTimeout;
    int                iRetSelect;
    ssize_t            iRecus;
    int                iDoitQuitter;

    if (argc != 4) {
        fprintf(stderr, "Usage: %s <shmid> <semid> <slot>\n", argv[0]);
        return 1;
    }

    iShmid = atoi(argv[1]);
    iSemid = atoi(argv[2]);
    iSlot = atoi(argv[3]);

    if (iShmid < 0 || iSemid < 0 || iSlot < 0 || iSlot >= MAX_GROUPES_SRV) {
        fprintf(stderr, "Arguments GroupeISY invalides (slot=%d)\n", iSlot);
        return 1;
    }

    pstShm = (SHM_SRV *)shmat(iShmid, NULL, 0);
    if (pstShm == (void *)-1) {
        perror("Erreur shmat SHM_SRV");
        return 1;
    }

    if (isy_installer_signal(SIGINT, gerer_signal, 0) == -1 ||
        isy_installer_signal(SIGTERM, gerer_signal, 0) == -1) {
        shmdt(pstShm);
        return 1;
    }

    if (isy_sem_p(iSemid, SEM_SRV_MUTEX) == -1) {
        perror("Erreur semop P SEM_SRV_MUTEX");
        shmdt(pstShm);
        return 1;
    }

    if (!pstShm->stGroupes[iSlot].iActif) {
        isy_sem_v(iSemid, SEM_SRV_MUTEX);
        fprintf(stderr, "Groupe slot %d inactif\n", iSlot);
        shmdt(pstShm);
        return 1;
    }

    iPort = pstShm->stGroupes[iSlot].iPort;
    isy_copier_chaine(cpNomGroupe, pstShm->stGroupes[iSlot].cpNom, sizeof(cpNomGroupe));
    isy_copier_chaine(cpModerateur, pstShm->stGroupes[iSlot].cpModerateur, sizeof(cpModerateur));

    if (isy_sem_v(iSemid, SEM_SRV_MUTEX) == -1) {
        perror("Erreur semop V SEM_SRV_MUTEX");
        shmdt(pstShm);
        return 1;
    }

    printf("Lancement du groupe de discussion %s, moderateur %s\n",
           cpNomGroupe, cpModerateur);
    fflush(stdout);

    iSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (iSock == -1) {
        perror("Erreur creation socket UDP GroupeISY");
        shmdt(pstShm);
        return 1;
    }

    iOpt = 1;
    if (setsockopt(iSock, SOL_SOCKET, SO_REUSEADDR, &iOpt, sizeof(iOpt)) == -1) {
        perror("Erreur setsockopt SO_REUSEADDR");
    }

    memset(&stAddr, 0, sizeof(stAddr));
    stAddr.sin_family = AF_INET;
    stAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    stAddr.sin_port = htons((uint16_t)iPort);

    if (bind(iSock, (struct sockaddr *)&stAddr, sizeof(stAddr)) == -1) {
        perror("Erreur bind socket UDP GroupeISY");
        close(iSock);
        shmdt(pstShm);
        return 1;
    }

    iDoitQuitter = 0;
    while (!g_iStop && !iDoitQuitter) {
        if (traiter_actions_shm(iSemid, pstShm, iSlot, iSock, &iDoitQuitter) == -1) {
            break;
        }
        if (iDoitQuitter || g_iStop) {
            break;
        }

        FD_ZERO(&stReadFds);
        FD_SET(iSock, &stReadFds);
        stTimeout.tv_sec = 0;
        stTimeout.tv_usec = SELECT_TIMEOUT_US;

        iRetSelect = select(iSock + 1, &stReadFds, NULL, NULL, &stTimeout);
        if (iRetSelect == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("Erreur select GroupeISY");
            break;
        }

        if (iRetSelect > 0 && FD_ISSET(iSock, &stReadFds)) {
            iRecus = isy_recevoir_udp(iSock, &stMsg, &stClientAddr);
            if (iRecus == -1) {
                if (errno == EINTR) {
                    continue;
                }
                perror("Erreur recvfrom GroupeISY");
                continue;
            }
            if (iRecus != (ssize_t)sizeof(stMsg)) {
                continue;
            }

            /* Garantir la terminaison nulle des chaines recues */
            stMsg.Ordre[MAX_ORDRE - 1] = '\0';
            stMsg.Emetteur[MAX_NOM - 1] = '\0';
            stMsg.Texte[MAX_TEXTE - 1] = '\0';
            stMsg.Groupe[MAX_GROUPE_NOM - 1] = '\0';
            stMsg.Cible[MAX_GROUPE_NOM - 1] = '\0';
            stMsg.Ip[MAX_IP - 1] = '\0';

            traiter_message_udp(iSemid, pstShm, iSlot, iSock, &stMsg, &stClientAddr);
        }
    }

    if (close(iSock) == -1) {
        perror("Erreur close socket GroupeISY");
    }
    if (shmdt(pstShm) == -1) {
        perror("Erreur shmdt SHM_SRV");
    }

    return 0;
}
