# ISY — Messagerie Instantanée en Ligne de Commande (I Seek You)

Projet de messagerie instantanée en C reposant sur des sockets UDP, de la mémoire partagée (SHM), des sémaphores System V, des processus (`fork`/`exec`) et des signaux (`SIGINT`).

## Architecture des exécutables

Le projet compile 4 programmes partageant les définitions de `Commun.h` :

| Exécutable | Rôle |
| :--- | :--- |
| `ServeurISY` | Processus serveur principal : écoute sur le port configuré (8000 par défaut), gère les groupes (création, suppression, liste, connexion, déconnexion, modération) et communique avec les processus `GroupeISY` via SHM + sémaphores. |
| `GroupeISY` | Processus lancé par `ServeurISY` pour chaque groupe actif : écoute sur un port dédié (`80xx`) et redistribue les messages aux membres du groupe. |
| `ClientISY` | Interface en ligne de commande pour l'utilisateur : envoie les requêtes au serveur et les messages au(x) groupe(s) rejoint(s), lance un processus `AffichageISY` par groupe rejoint et communique avec lui via SHM. |
| `AffichageISY` | Terminal d'affichage dédié à un groupe rejoint : affiche les messages reçus du processus `GroupeISY`. |

## Compilation

Compiler l'ensemble des 4 exécutables avec `gcc -Wall -Wextra -g` :

```bash
make
```

Nettoyer les fichiers objets (`.o`) et les exécutables :

```bash
make clean
```

Recompiler proprement depuis zéro :

```bash
make clean && make
```

## Format des fichiers de configuration

Les fichiers de configuration utilisent le format `CLE=VALEUR` (les lignes vides et les commentaires commençant par `#` sont ignorés).

### Configuration serveur (`serveur.conf`)

```ini
SERVER_IP=127.0.0.1
SERVER_PORT=8000
MAX_GROUPE=10
MAX_MEMBRES=20
BASE_GROUPE_PORT=8001
```

### Configuration client (`client.conf`, `client_<utilisateur>.conf`)

```ini
SERVER_IP=127.0.0.1
SERVER_PORT=8000
CLIENT_IP=127.0.0.1
CLIENT_PORT=6001
LOGIN=Franck
PASSWORD=franck
```

Des profils prêts à l'emploi sont fournis pour tester plusieurs clients en local :
- `client.conf` (par défaut si aucun argument n'est passé)
- `client_franck.conf` (port `6001`)
- `client_ludovic.conf` (port `6002`)
- `client_bertrand.conf` (port `6003`)
- `client_sophie.conf` (port `6004`)

## Lancement

1. Démarrer le serveur dans un premier terminal :

```bash
./ServeurISY
# ou avec un fichier de configuration spécifique :
./ServeurISY serveur.conf
```

2. Démarrer un ou plusieurs clients dans des terminaux distincts :

```bash
./ClientISY client_franck.conf
./ClientISY client_ludovic.conf
./ClientISY client_bertrand.conf
./ClientISY client_sophie.conf
```

(Sans argument, `./ClientISY` charge `client.conf`.)

3. Arrêt propre :

Utiliser `CTRL-C` (`SIGINT`) sur `ServeurISY` ou `ClientISY` pour fermer proprement les sockets, nettoyer les ressources IPC (SHM / sémaphores) et attendre la terminaison des processus fils.
