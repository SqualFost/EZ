#include "Commun.h"

/* Gestionnaire de signal pour arret propre sur CTRL-C */
static void gestionnaireSigint(int iSig)
{
    (void)iSig;
    printf("\nArret propre de ServeurISY\n");
    exit(0);
}

int main(int argc, char **argv)
{
    const char *cpFichierConf;
    struct sigaction stAction;
    int iRetourSystem;

    cpFichierConf = "serveur.conf";
    if (argc > 1) {
        cpFichierConf = argv[1];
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

    printf("ServeurISY initialise (config : %s)\n", cpFichierConf);
    exit(0);
}
