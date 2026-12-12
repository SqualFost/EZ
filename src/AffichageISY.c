#include "../include/Commun.h"

static volatile sig_atomic_t g_iStop = 0;

/* Gestionnaire de signal pour arret propre de AffichageISY */
static void gestionnaire_signal(int iSig)
{
    (void)iSig;
    g_iStop = 1;
}

/* Convertit une chaine en entier avec verification complete */
static int analyser_entier(const char *cpStr, int *piValeur)
{
    char *cpFin;
    long lVal;

    if (cpStr == NULL || cpStr[0] == '\0' || piValeur == NULL) {
        return -1;
    }

    errno = 0;
    lVal = strtol(cpStr, &cpFin, 10);
    if (errno != 0 || cpFin == cpStr || *cpFin != '\0' ||
        lVal != (long)(int)lVal) {
        return -1;
    }

    *piValeur = (int)lVal;
    return 0;
}

/* Affiche un evenement de SHM_Client s'il concerne le groupe suivi */
static void afficher_evenement(const ClientEvent *pstEv,
                               char *cpGroupeSuivi,
                               size_t szGroupeSuivi)
{
    if (strcmp(pstEv->cpOrdre, ORDRE_MES) == 0) {
        if (strcmp(pstEv->cpGroupe, cpGroupeSuivi) == 0) {
            printf("Message de %s : %s\n", pstEv->cpEmetteur, pstEv->cpTexte);
        }
    } else if (strcmp(pstEv->cpOrdre, ORDRE_NOT) == 0) {
        if (strcmp(pstEv->cpGroupe, cpGroupeSuivi) == 0) {
            printf("%s\n", pstEv->cpTexte);
        }
    } else if (strcmp(pstEv->cpOrdre, ORDRE_HIS) == 0) {
        if (strcmp(pstEv->cpGroupe, cpGroupeSuivi) == 0) {
            if (pstEv->iNouveauPort == 1) {
                printf("[Historique] %s\n", pstEv->cpTexte);
            } else {
                printf("[Historique] Message de %s : %s\n",
                       pstEv->cpEmetteur, pstEv->cpTexte);
            }
        }
    } else if (strcmp(pstEv->cpOrdre, ORDRE_PRV) == 0) {
        if (strcmp(pstEv->cpGroupe, cpGroupeSuivi) == 0) {
            printf("[Prive de %s] : %s\n", pstEv->cpEmetteur, pstEv->cpTexte);
        }
    } else if (strcmp(pstEv->cpOrdre, ORDRE_RED) == 0) {
        if (strcmp(pstEv->cpGroupe, cpGroupeSuivi) == 0) {
            isy_copier_chaine(cpGroupeSuivi, pstEv->cpNouveauGroupe, szGroupeSuivi);
            printf("[Fusion] Groupe redirige vers %s (moderateur %s)\n",
                   pstEv->cpNouveauGroupe, pstEv->cpNouveauMod);
        }
    }
}

int main(int argc, char **argv)
{
    int iShmid;
    int iSemid;
    int iSlot;
    SHM_Client *pstShm;
    char cpGroupeSuivi[MAX_GROUPE_NOM];
    char cpModerateur[MAX_NOM];
    unsigned long ulLastSeq;
    unsigned long ulMaxSeq;
    int iArret;
    int iRet;
    int iCount;
    int iWriteIdx;
    int iStart;
    int iIdx;
    int iK;

    if (argc != 4) {
        fprintf(stderr, "Usage : %s <iShmid> <iSemid> <iSlot>\n", argv[0]);
        return 1;
    }

    if (analyser_entier(argv[1], &iShmid) == -1 ||
        analyser_entier(argv[2], &iSemid) == -1 ||
        analyser_entier(argv[3], &iSlot) == -1) {
        fprintf(stderr, "Erreur : arguments invalides\n");
        return 1;
    }

    if (iShmid < 0 || iSemid < 0 || iSlot < 0 || iSlot >= MAX_AFFICHAGES) {
        fprintf(stderr, "Erreur : iSlot hors limites (%d)\n", iSlot);
        return 1;
    }

    pstShm = (SHM_Client *)shmat(iShmid, NULL, 0);
    if (pstShm == (void *)-1) {
        perror("Erreur shmat SHM_Client");
        return 1;
    }

    if (isy_installer_signal(SIGINT, gestionnaire_signal, 0) == -1 ||
        isy_installer_signal(SIGTERM, gestionnaire_signal, 0) == -1) {
        if (shmdt(pstShm) == -1) {
            perror("Erreur shmdt SHM_Client");
        }
        return 1;
    }

    /* Lecture initiale du slot et affichage de l'en-tete */
    if (isy_sem_p(iSemid, SEM_CLI_MUTEX) == -1) {
        if (errno != EIDRM && errno != EINVAL) {
            perror("Erreur semop P SEM_CLI_MUTEX");
        }
        if (shmdt(pstShm) == -1) {
            perror("Erreur shmdt SHM_Client");
        }
        return 1;
    }

    iArret = (pstShm->iClientArret != 0 || pstShm->stSlots[iSlot].iFermerSlot != 0);
    isy_copier_chaine(cpGroupeSuivi, pstShm->stSlots[iSlot].cpGroupe,
                      sizeof(cpGroupeSuivi));
    isy_copier_chaine(cpModerateur, pstShm->stSlots[iSlot].cpModerateur,
                      sizeof(cpModerateur));

    if (isy_sem_v(iSemid, SEM_CLI_MUTEX) == -1) {
        if (errno != EIDRM && errno != EINVAL) {
            perror("Erreur semop V SEM_CLI_MUTEX");
        }
    }

    if (iArret) {
        if (shmdt(pstShm) == -1) {
            perror("Erreur shmdt SHM_Client");
        }
        return 0;
    }

    printf("Groupe de discussion %s moderateur %s\n", cpGroupeSuivi, cpModerateur);
    fflush(stdout);

    /* Boucle de reception des evenements via le semaphore dedie au slot */
    while (!g_iStop) {
        iRet = isy_sem_p_intr(iSemid, SEM_CLI_SLOT_BASE + iSlot);
        if (iRet == -1) {
            if (errno == EINTR) {
                if (g_iStop) {
                    break;
                }
                continue;
            }
            if (errno == EIDRM || errno == EINVAL) {
                break;
            }
            perror("Erreur semop attente AffichageISY");
            break;
        }

        if (g_iStop) {
            break;
        }

        if (isy_sem_p(iSemid, SEM_CLI_MUTEX) == -1) {
            if (errno != EIDRM && errno != EINVAL) {
                perror("Erreur semop P SEM_CLI_MUTEX");
            }
            break;
        }

        if (pstShm->iClientArret != 0 || pstShm->stSlots[iSlot].iFermerSlot != 0) {
            if (isy_sem_v(iSemid, SEM_CLI_MUTEX) == -1) {
                if (errno != EIDRM && errno != EINVAL) {
                    perror("Erreur semop V SEM_CLI_MUTEX");
                }
            }
            break;
        }

        ulLastSeq = pstShm->stSlots[iSlot].ulLastSeq;
        ulMaxSeq = ulLastSeq;

        iCount = pstShm->iCount;
        if (iCount < 0) {
            iCount = 0;
        } else if (iCount > SHM_EVENT_BUF) {
            iCount = SHM_EVENT_BUF;
        }

        iWriteIdx = pstShm->iWriteIdx % SHM_EVENT_BUF;
        if (iWriteIdx < 0) {
            iWriteIdx += SHM_EVENT_BUF;
        }
        iStart = (iWriteIdx - iCount + SHM_EVENT_BUF) % SHM_EVENT_BUF;

        for (iK = 0; iK < iCount; iK++) {
            const ClientEvent *pstEv;

            iIdx = (iStart + iK) % SHM_EVENT_BUF;
            pstEv = &pstShm->stEvents[iIdx];

            if (pstEv->ulSeq <= ulLastSeq) {
                continue;
            }
            if (pstEv->ulSeq > ulMaxSeq) {
                ulMaxSeq = pstEv->ulSeq;
            }

            afficher_evenement(pstEv, cpGroupeSuivi, sizeof(cpGroupeSuivi));
        }

        pstShm->stSlots[iSlot].ulLastSeq = ulMaxSeq;
        isy_copier_chaine(cpGroupeSuivi, pstShm->stSlots[iSlot].cpGroupe,
                          sizeof(cpGroupeSuivi));

        if (isy_sem_v(iSemid, SEM_CLI_MUTEX) == -1) {
            if (errno != EIDRM && errno != EINVAL) {
                perror("Erreur semop V SEM_CLI_MUTEX");
            }
            break;
        }

        fflush(stdout);
    }

    if (shmdt(pstShm) == -1) {
        perror("Erreur shmdt SHM_Client");
        return 1;
    }

    return 0;
}
