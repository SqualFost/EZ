# Document de Conception Technique — Projet ISY (I Seek You)

Ce document décrit l'architecture logicielle, le protocole réseau UDP, le modèle de mémoire partagée (SHM) et de synchronisation par sémaphores System V définis dans `include/Commun.h`, conformément à `Enonce_ISY.pdf` (Figure 3 — Objectif 2), à l'Issue #12 (*Fusionner deux groupes*) et à l'Issue #13 (*Fonctionnalité novatrice*).

---

## 1. Architecture logicielle (Figure 3)

Le système repose sur 4 exécutables compilés dans `bin/` depuis `src/ServeurISY.c`, `src/GroupeISY.c`, `src/ClientISY.c` et `src/AffichageISY.c` (objets dans `build/`), partageant un unique en-tête `include/Commun.h`.

```mermaid
flowchart LR
    subgraph Serveur["Machine Serveur"]
        SRV["ServeurISY\n(UDP :8000)"]
        SHMS["SHM_SRV + sem_srv\n(Groupes, Membres, Actions, Historique)"]
        GRP1["GroupeISY_1\n(UDP :8001)"]
        GRP2["GroupeISY_2\n(UDP :8002)"]
        SRV <--> SHMS
        SHMS <--> GRP1
        SHMS <--> GRP2
    end

    subgraph Client1["Client 1 (Franck)"]
        CLI1["ClientISY\n(UDP :6001)"]
        SHMC1["SHM_Client + sem_cli"]
        AFF1["AffichageISY (slot 0)"]
        CLI1 <--> SHMC1
        SHMC1 --> AFF1
    end

    subgraph Client2["Client 2 (Multi-groupes)"]
        CLI2["ClientISY\n(UDP :6002)"]
        SHMC2["SHM_Client + sem_cli"]
        AFF2A["AffichageISY (slot 0)"]
        AFF2B["AffichageISY (slot 1)"]
        CLI2 <--> SHMC2
        SHMC2 --> AFF2A
        SHMC2 --> AFF2B
    end

    CLI1 <-->|"UDP (CRE, LIS, REJ, DEL, FUS, DEC)"| SRV
    CLI2 <-->|"UDP (CON, LIS, REJ, QUI, DEC)"| SRV
    CLI1 <-->|"UDP (MES, LST, STA, PRV, HIS, NOT, RED)"| GRP1
    CLI2 <-->|"UDP (MES, NOT, HIS)"| GRP1
    CLI2 <-->|"UDP (MES, NOT, HIS)"| GRP2
```

### Principes structurants

1. **Séparation réseau / affichage côté client** : `AffichageISY` n'ouvre aucune socket réseau. Tout le trafic UDP transite par `ClientISY`, qui dépose les messages reçus dans `SHM_Client` et réveille le(s) processus `AffichageISY` concernés.
2. **Isolation multi-clients sur une même machine** :
   - Chaque `ClientISY` écoute sur son propre port UDP (`CLIENT_PORT`, ex. `6001..6004` via `config/client_*.conf`).
   - Chaque `ClientISY` alloue sa propre `SHM_Client` et son jeu de sémaphores `sem_cli` en `IPC_PRIVATE` et passe `iShmid`, `iSemid` et l'indice `iSlot` en arguments à `bin/AffichageISY` (résolu relativement à `argv[0]`) lors du lancement du terminal dédié (`TERMINAL=auto` : `Terminal.app` sous macOS ou `xterm` sous Linux ; mode headless `/tmp/affichage_<login>_<groupe>.log` si `ISY_NO_TERMINAL=1` ou sans `DISPLAY` sous Linux). Cela élimine toute collision de clés `ftok` et toute dépendance au répertoire courant du nouveau terminal.
3. **Côté serveur** : `ServeurISY` charge `config/serveur.conf` par défaut (avec repli sur `serveur.conf`), crée `SHM_SRV` et `sem_srv` (`IPC_PRIVATE`), les passe en arguments (`iShmid`, `iSemid`, `iSlotGroupe`) à chaque processus `bin/GroupeISY` (résolu relativement à `argv[0]`) lancé par `fork()` + `execl()`, et écoute les commandes de contrôle sur `SERVER_PORT` (`8000` par défaut).

---

## 2. Protocole réseau UDP (`struct_message`)

Tous les échanges réseau utilisent `struct struct_message` définie dans `include/Commun.h` :

| Champ | Type | Rôle |
| :--- | :--- | :--- |
| `Ordre` | `char[4]` | Code d'ordre sur 3 caractères + `\0` (`CON`, `MES`, etc.) |
| `Emetteur` | `char[20]` | Login de l'utilisateur émetteur |
| `Texte` | `char[100]` | Texte du message, détail d'erreur ou liste formatée |
| `Groupe` | `char[32]` | Nom du groupe concerné (ou groupe source pour `FUS`) |
| `Cible` | `char[32]` | Membre ciblé (`DEL`, `PRV`) ou groupe destination (`FUS`) |
| `MotDePasse` | `char[32]` | Mot de passe utilisateur (`CON`) ou de groupe (`CRE`, `REJ`) |
| `Ip` | `char[16]` | Adresse IP associée (client ou groupe) |
| `iPort` | `int` | Port UDP associé (client pour réponse ou groupe pour discussion) |
| `iMaxMembres` | `int` | Capacité maximale demandée ou configurée pour le groupe |
| `iCodeRetour` | `int` | `ISY_OK` (`0`) ou code d'erreur `ISY_ERR_*` |
| `iNbParticipants` | `int` | Nombre de participants actifs (`STA` / `LIS`) |
| `iNbMessages` | `int` | Nombre total de messages échangés (`STA`) |

### Catalogue des ordres

| Ordre | Sens | Signification |
| :--- | :--- | :--- |
| `CON` | `ClientISY -> ServeurISY` | Connexion et authentification (`Emetteur`, `MotDePasse`, `Ip`, `iPort`) |
| `DEC` | `ClientISY -> ServeurISY` | Déconnexion propre du client (retire ses adhésions aux groupes) |
| `CRE` | `ClientISY -> ServeurISY` | Création d'un groupe (`Groupe`, `iMaxMembres`, `MotDePasse`) |
| `SUP` | `ClientISY -> ServeurISY` | Suppression d'un groupe par son modérateur |
| `LIS` | `ClientISY -> ServeurISY` | Liste des groupes actifs sur le serveur |
| `REJ` | `ClientISY -> ServeurISY` | Rejoindre un groupe (vérifie non-banni, mot de passe, capacité ; renvoie le port `80xx`) |
| `QUI` | `ClientISY -> ServeurISY` | Quitter un groupe (met à jour `SHM_SRV` et notifie `GroupeISY`) |
| `DEL` | `ClientISY -> ServeurISY` | Modération : `Delete <membre>` par le créateur/modérateur (`banni` + expulsion) |
| `FUS` | `ClientISY -> ServeurISY` | Fusionner `Groupe` (source) vers `Cible` (destination) *(Issue #12)* |
| `MES` | `ClientISY <-> GroupeISY` | Publication et redistribution d'un message de discussion |
| `LST` | `ClientISY <-> GroupeISY` | Demande / réponse de la liste des membres connectés (`cmd` -> `list`) |
| `STA` | `ClientISY <-> GroupeISY` | Demande / réponse des statistiques temps réel (`cmd` -> `stats`) *(Issue #13)* |
| `PRV` | `ClientISY <-> GroupeISY` | Envoi d'un message privé `@pseudo <texte>` *(Issue #13)* |
| `HIS` | `GroupeISY -> ClientISY` | Rejeu d'un message d'historique lors du `REJ` *(Issue #13)* |
| `NOT` | `GroupeISY -> ClientISY` | Notification système (`Action de <mod> : ...`) |
| `RED` | `GroupeISY -> ClientISY` | Redirection vers le groupe destination suite à une fusion (`FUS`) *(Issue #12)* |
| `CMD` | `ClientISY -> Serveur/Groupe` | Ordre générique réservé pour commandes textuelles |
| `ACK` / `ERR` | `Serveur/Groupe -> Client` | Acquittement positif (`ISY_OK`) ou erreur (`ISY_ERR_*` + `Texte`) |

### Codes de retour (`iCodeRetour`)

- `ISY_OK (0)` : opération réussie.
- `ISY_ERR_AUTH (-2)` : identifiants invalides ou utilisateur déjà connecté avec un autre mot de passe.
- `ISY_ERR_EXISTE (-3)` : un groupe portant ce nom existe déjà.
- `ISY_ERR_INTROUVABLE (-4)` : groupe ou membre cible inexistant.
- `ISY_ERR_PLEIN (-5)` : `NbGroupeActif == MaxGroupe` ou groupe ayant atteint `iMaxMembres`.
- `ISY_ERR_BANNI (-6)` : utilisateur banni du groupe (suite à `Delete`).
- `ISY_ERR_DROITS (-7)` : action réservée au modérateur/créateur du groupe.
- `ISY_ERR_MDP_GROUPE (-8)` : mot de passe du groupe incorrect.
- `ISY_ERR_DEJA_MEMBRE (-9)` : utilisateur déjà présent dans le groupe.
- `ISY_ERR_FUSION (-10)` : fusion impossible (groupes identiques, modérateur différent, capacité insuffisante).

---

## 3. Mémoire partagée et synchronisation System V

### 3.1 Côté serveur : `SHM_SRV` et `sem_srv`

- **Jeu de sémaphores (`NB_SEM_SRV = 1 + MAX_GROUPES_SRV`)** :
  - `SEM_SRV_MUTEX (0)` initialisé à `1` : protège tous les accès en lecture/écriture à `SHM_SRV`.
  - `SEM_SRV_GRP_BASE + idx` (`1..10`) initialisés à `0` : sémaphore de notification par slot de groupe.
- **Structure `SHM_SRV`** :
  - État global : `iServeurArret`, `iMaxGroupes`, `iNbGroupesActifs`, `iNbClientsActifs`.
  - Table des clients connectés : `stClients[MAX_CLIENTS_SRV]`.
  - Table des groupes : `stGroupes[MAX_GROUPES_SRV]` contenant pour chaque groupe :
    - Métadonnées : `iActif`, `iPidGroupe`, `iPort` (`8001 + idx`), `cpNom`, `cpModerateur`, `cpMotDePasse`, `iMaxMembres`, `iNbParticipants`, `iNbMessages`.
    - Membres et bannis : `stMembres[MAX_MEMBRES_GRP]`, `cpBannis[MAX_BANNIS_GRP][MAX_NOM]`.
    - File d'actions serveur -> groupe : `stActions[MAX_ACTIONS_GRP]` (`ACT_EXCLURE`, `ACT_FUSIONNER`, `ACT_SUPPRIMER`, `ACT_REJ_HISTORIQUE`).
    - Historique circulaire : `stHistorique[MAX_HISTORIQUE]` (`20` derniers messages).
- **Mécanisme de boucle `GroupeISY`** : `GroupeISY` utilise `select()` avec un timeout court (ex. `200 ms`) sur sa socket UDP afin de traiter immédiatement les messages réseau entrants tout en dépiler régulièrement `stActions` et `iServeurArret` / `iArretDemande` sous `SEM_SRV_MUTEX`.

### 3.2 Côté client : `SHM_Client` et `sem_cli`

Pour respecter la Figure 3 (`Client_3` avec 2 terminaux `AffichageISY` attachés à une unique `SHM_Client`), il faut éviter qu'un `AffichageISY` ne « vole » le réveil sémaphore destiné à un autre terminal :

- **Jeu de sémaphores (`NB_SEM_CLI = 1 + MAX_AFFICHAGES`)** :
  - `SEM_CLI_MUTEX (0)` initialisé à `1` : protège `SHM_Client`.
  - `SEM_CLI_SLOT_BASE + slot` (`1..16`) initialisés à `0` : **sonnette dédiée à chaque slot `AffichageISY`**.
- **Fonctionnement** :
  1. Lorsqu'un groupe est rejoint, `ClientISY` alloue un `AffichageSlot` libre (`iActif = 1`, `cpGroupe`, `cpModerateur`, `iPortGroupe`, `ulLastSeq = ulNextSeq - 1`, `iFermerSlot = 0`) et lance `AffichageISY` avec `(iShmid, iSemid, iSlot)`.
  2. Le processus récepteur UDP de `ClientISY` écrit chaque événement (`MES`, `NOT`, `HIS`, `PRV`, `RED`) dans le buffer circulaire `stEvents[SHM_EVENT_BUF]` avec un numéro de séquence monotone `ulSeq = ulNextSeq++`, puis appelle `isy_sem_v(iSemid, SEM_CLI_SLOT_BASE + slot)` pour chaque slot actif correspondant au groupe.
  3. Chaque `AffichageISY` attend sur son propre sémaphore (`isy_sem_p_intr(iSemid, SEM_CLI_SLOT_BASE + iSlot)`), consomme tous les événements `ulSeq > ulLastSeq` filtrés sur son `cpGroupe`, met à jour `ulLastSeq`, et affiche immédiatement avec `fflush(stdout)`.
  4. À la fermeture d'un groupe (`QUI`, exclusion, suppression) ou sur `CTRL-C`, `ClientISY` positionne `iFermerSlot = 1` (ou `iClientArret = 1`), réveille les slots concernés via `sem_v`, attend leurs terminaisons via `waitpid()`, puis détruit `SHM_Client` et `sem_cli` (`IPC_RMID`).

### 3.3 Portabilité macOS / Linux et robustesse

- `union semun` est protégé par `#if defined(__linux__)` dans `include/Commun.h` (déjà défini dans `<sys/sem.h>` sur macOS), et `isy_sem_setval` passe toujours une `union semun` complète (obligatoire sur ARM64 macOS).
- `<sys/wait.h>` est utilisé partout (jamais `<wait.h>`).
- `sigaction` sans `SA_RESTART` permet d'interrompre proprement les appels bloquants (`recvfrom`, `fgets`, `semop`) via un drapeau `volatile sig_atomic_t`. Les helpers de sémaphores et sockets gèrent `EINTR` proprement.

---

## 4. Issue #12 : Fusionner deux groupes (`FUS` / `RED`)

La fonctionnalité *Fusionner deux groupes* (présente dans `docs/uml/UseCaseGeneral.uml` et `docs/uml/UseCaseFusionnerGroupes.uml`) permet au modérateur de fusionner un groupe source `src` dans un groupe destination `dst`.

### Préconditions vérifiées par `ServeurISY`

1. Les deux groupes `src` et `dst` existent et sont actifs, avec `src != dst`.
2. L'utilisateur demandeur (`Emetteur`) est le modérateur (`cpModerateur`) **à la fois** de `src` et de `dst` (sinon `ISY_ERR_DROITS`).
3. Pour chaque membre actif de `src` absent de `dst` :
   - S'il est banni de `dst`, il n'est pas transféré (ou est notifié de l'exclusion).
   - Le nombre total de membres uniques résultant ne dépasse pas `dst.iMaxMembres` (sinon `ISY_ERR_FUSION`).

### Séquence d'exécution

1. `ClientISY` envoie `ORDRE_FUS` (`Groupe = src`, `Cible = dst`) à `ServeurISY`.
2. Sous `SEM_SRV_MUTEX`, `ServeurISY` fusionne les listes de membres de `src` dans `dst` (sans doublons), enregistre une action `ACT_FUSIONNER` dans `src` (`cpDestGroupe = dst`, `iPort = dst.iPort`, `cpAuteur = mod`), positionne `src.iArretDemande = 1`, et décrémente `iNbGroupesActifs`.
3. `ServeurISY` répond `ORDRE_ACK` à l'émetteur.
4. `GroupeISY(src)` lit `ACT_FUSIONNER` dans `SHM_SRV` et envoie à chacun de ses membres :
   - `ORDRE_NOT` : `Action de <mod> : Groupe <src> fusionne vers <dst>`
   - `ORDRE_RED` : `Groupe = <src>`, `Cible = <dst>`, `Emetteur = <dst.cpModerateur>`, `iPort = <dst.iPort>`
5. À réception de `ORDRE_RED`, chaque `ClientISY` met à jour le port cible de sa session de groupe (`src -> dst.iPort`) et pousse un événement `RED` dans `SHM_Client` pour que l'`AffichageISY` associé mette à jour son groupe suivi (`src -> dst`) et affiche la notification sans fermer le terminal.
6. `GroupeISY(src)` termine proprement sa boucle et `ServeurISY` récupère son statut (`waitpid`).

---

## 5. Issue #13 : Fonctionnalité novatrice

Conformément à l'énoncé (*« Chaque groupe devra proposer une idée novatrice et l'implémenter dans sa solution. Côté serveur les programmes échangent et se synchronisent via SHM et sémaphores »*), le projet intègre une suite cohérente de 3 extensions centrées sur `SHM_SRV` :

1. **Historique circulaire en `SHM_SRV` et rattrapage automatique à l'arrivée (`HIS`)** :
   - Chaque `GroupeSHM` conserve un tampon circulaire `stHistorique[20]` des 20 derniers messages/actions échangés, protégé par `SEM_SRV_MUTEX`.
   - Lorsqu'un utilisateur rejoint un groupe (`REJ`), `ServeurISY` empile `ACT_REJ_HISTORIQUE` avec l'adresse `(cpIp, iPort)` du nouvel arrivant. `GroupeISY` lui rejoue immédiatement les messages stockés via `ORDRE_HIS`, affichés dans `AffichageISY` sous la forme `[Historique] Message de <auteur> : <texte>`.
2. **Statistiques temps réel via `SHM_SRV` (`cmd` -> `stats` / `STA`)** :
   - Dans le mode commande (`cmd`), la saisie de `stats` envoie `ORDRE_STA` à `GroupeISY`.
   - `GroupeISY` lit directement les compteurs partagés dans `SHM_SRV` (`iNbParticipants`, `iMaxMembres`, `iNbMessages`, `iPort`, `cpModerateur`) et retourne un résumé formaté sans perturber les traces standard `list` / `Delete`.
3. **Messages privés ciblés `@pseudo <message>` (`PRV`)** :
   - Dans le mode saisie (`Message :`), si le texte commence par `@<pseudo> <corps>`, `ClientISY` émet `ORDRE_PRV` (`Cible = <pseudo>`, `Texte = <corps>`) vers `GroupeISY`.
   - `GroupeISY` vérifie l'appartenance de `<pseudo>` dans `stMembres` et ne transmet le message qu'à `<pseudo>` (et en confirmation à l'émetteur), affiché sous la forme `[Prive de <emetteur>] : <corps>`.

Ces 3 fonctionnalités enrichissent l'expérience utilisateur tout en préservant à l'identique les menus et traces BASH spécifiés aux pages 6 à 9 de `Enonce_ISY.pdf`.
