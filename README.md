# ISY — Messagerie Instantanée en Ligne de Commande (I Seek You)

Projet de messagerie instantanée en C reposant sur des sockets UDP, de la mémoire partagée (SHM), des sémaphores System V, des processus (`fork`/`exec`) et des signaux (`SIGINT`).

## Architecture des exécutables

Le projet compile 4 programmes partageant les définitions de [`include/Commun.h`](include/Commun.h) :

| Exécutable | Source | Rôle |
| :--- | :--- | :--- |
| `bin/ServeurISY` | `src/ServeurISY.c` | Processus serveur principal : écoute sur le port configuré (8000 par défaut), gère les groupes (création, suppression, liste, connexion, déconnexion, modération, fusion) et communique avec les processus `GroupeISY` via SHM + sémaphores. |
| `bin/GroupeISY` | `src/GroupeISY.c` | Processus lancé par `ServeurISY` pour chaque groupe actif : écoute sur un port dédié (`80xx`) et redistribue les messages, statistiques, historique et messages privés aux membres du groupe. |
| `bin/ClientISY` | `src/ClientISY.c` | Interface en ligne de commande pour l'utilisateur : envoie les requêtes au serveur et les messages au(x) groupe(s) rejoint(s), lance un processus `AffichageISY` par groupe rejoint et communique avec lui via SHM. |
| `bin/AffichageISY` | `src/AffichageISY.c` | Terminal d'affichage dédié à un groupe rejoint : affiche les messages, notifications, historique et messages privés reçus du processus `GroupeISY`. |

## Structure du dépôt

- `include/` : en-tête partagé (`Commun.h`).
- `src/` : sources C (`ServeurISY.c`, `GroupeISY.c`, `ClientISY.c`, `AffichageISY.c`).
- `config/` : fichiers de configuration locaux (`serveur.conf`, `client.conf`, `client_*.conf`).
- `docker/`, `Dockerfile`, `docker-compose.yml` : configurations et orchestration pour les tests distribués multi-conteneurs (`docker/*.conf`).
- `docs/uml/` : diagrammes de cas d'utilisation PlantUML (`.uml`) et rendus `.png`.
- `build/` et `bin/` : répertoires générés lors de la compilation (`*.o` et exécutables).
- `CONCEPTION.md` : architecture technique détaillée (protocole UDP, SHM, sémaphores, Issues #12 et #13).
- `HANDOFF.md` : guide de reprise technique pour les développeurs et agents.

## Compilation

Compiler l'ensemble des 4 exécutables dans `bin/` (et les objets dans `build/`) avec `gcc -Wall -Wextra -g -Iinclude` :

```bash
make
```

Nettoyer les répertoires `build/` et `bin/` :

```bash
make clean
```

Recompiler proprement depuis zéro :

```bash
make clean && make
```

## Format des fichiers de configuration

Les fichiers de configuration utilisent le format `CLE=VALEUR` (les lignes vides et les commentaires commençant par `#` sont ignorés).

### Configuration serveur (`config/serveur.conf`)

```ini
SERVER_IP=127.0.0.1
SERVER_PORT=8000
MAX_GROUPE=10
MAX_MEMBRES=20
BASE_GROUPE_PORT=8001
```

### Configuration client (`config/client.conf`, `config/client_<utilisateur>.conf`)

```ini
SERVER_IP=127.0.0.1
SERVER_PORT=8000
CLIENT_IP=127.0.0.1
CLIENT_PORT=6001
LOGIN=Franck
PASSWORD=franck
TERMINAL=auto
```

Des profils prêts à l'emploi sont fournis dans `config/` pour tester plusieurs clients en local :
- `config/client.conf` (par défaut si aucun argument n'est passé, avec repli sur `client.conf`)
- `config/client_franck.conf` (port `6001`)
- `config/client_ludovic.conf` (port `6002`)
- `config/client_bertrand.conf` (port `6003`)
- `config/client_sophie.conf` (port `6004`)

`TERMINAL=auto` ouvre `Terminal.app` sous macOS ou `xterm` sous Linux (bascule automatiquement en mode headless si `DISPLAY` est absent sous Linux ou si `ISY_NO_TERMINAL=1` est défini, avec journaux dans `/tmp/affichage_<login>_<groupe>.log`).

## Lancement

1. Démarrer le serveur dans un premier terminal :

```bash
./bin/ServeurISY config/serveur.conf
# ou sans argument (charge config/serveur.conf par défaut) :
./bin/ServeurISY
```

2. Démarrer un ou plusieurs clients dans des terminaux distincts :

```bash
./bin/ClientISY config/client_franck.conf
./bin/ClientISY config/client_ludovic.conf
./bin/ClientISY config/client_bertrand.conf
./bin/ClientISY config/client_sophie.conf
```

(Sans argument, `./bin/ClientISY` charge `config/client.conf`. Les binaires `GroupeISY` et `AffichageISY` sont automatiquement résolus dans le même répertoire que l'exécutable appelant, soit `bin/`.)

Pour tester en mode headless sans ouvrir de fenêtre de terminal :

```bash
ISY_NO_TERMINAL=1 ./bin/ClientISY config/client_franck.conf
```

> **Affichage temps réel intégré** : pendant un dialogue actif (`Message : ` / `Commande : `), les messages, notifications, l'historique, les messages privés et les fusions concernant le groupe actif sont affichés en direct à la fois dans le terminal `AffichageISY` dédié et directement dans le terminal `ClientISY`.

3. Arrêt propre :

Utiliser `CTRL-C` (`SIGINT`) sur `ServeurISY` ou `ClientISY` pour fermer proprement les sockets, nettoyer les ressources IPC (SHM / sémaphores) et attendre la terminaison des processus fils.

## Exécution distribuée avec Docker

Une configuration multi-conteneurs (`Dockerfile`, `docker-compose.yml`, `docker/*.conf`) permet de compiler sous Linux (`debian:bookworm-slim`) les binaires dans `/app/bin/` et d'exécuter `./bin/ServeurISY` ainsi que 4 clients `./bin/ClientISY` distincts en UDP/UNICAST sur le sous-réseau bridge `172.28.0.0/24` :
- `serveur` : `172.28.0.10` (`docker/serveur.conf`)
- `client-franck` : `172.28.0.11` (`docker/client_franck.conf`)
- `client-ludovic` : `172.28.0.12` (`docker/client_ludovic.conf`)
- `client-bertrand` : `172.28.0.13` (`docker/client_bertrand.conf`)
- `client-sophie` : `172.28.0.14` (`docker/client_sophie.conf`)

Construire l'image et lancer le serveur puis les clients en mode headless (`ISY_NO_TERMINAL=1`, les messages entrants sont affichés directement dans le terminal `ClientISY` actif et également enregistrés par `AffichageISY` dans `/tmp/affichage_<login>_<groupe>.log` dans chaque conteneur) :

```bash
docker compose build
docker compose up -d serveur
docker compose run --rm client-franck
# Dans d'autres terminaux :
docker compose run --rm client-ludovic
docker compose run --rm client-bertrand
docker compose run --rm client-sophie
# Ou démarrer tous les conteneurs puis s'y attacher :
docker compose up -d
# Nettoyage complet :
docker compose down -v
```
