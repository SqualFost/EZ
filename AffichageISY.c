#include "Commun.h"

/* Gestionnaire de signal pour arret propre de l'affichage */
static void gestionnaireSigint(int iSig)
{
    (void)iSig;
    printf("\nArret propre de AffichageISY\n");
    exit(0);
}

int main(int argc, char **argv)
{
    const char *cpNomGroupe;
    struct sigaction stAction;
    int iRetourSystem;

    cpNomGroupe = "defaut";
    if (argc > 1) {
        cpNomGroupe = argv[1];
    }

    memset(&stAction, 0, sizeof(stAction));
    stAction.sa_handler = gestionnaireSigint;
    sigemptyset(&stAction.sa_mask);
    stAction.sa_flags = 0;

    iRetourSystem = sigaction(SIGINT, &stAction, NULL);
    if (iRetourSystem == -1) {
        perror("Erreur sigaction SIGINT");
        exit(1);
    }

    printf("AffichageISY initialise (groupe : %s)\n", cpNomGroupe);
    exit(0);
}
