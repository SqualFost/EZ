# Handoff Guide — ISY (I Seek You)

> Technical onboarding and reference document for developers and AI agents continuing work on this repository.

---

## 1. Project Goal & Current Status

**ISY (*I Seek You*)** is a C systems-programming project implementing a multi-user, multi-group CLI instant messaging system over **UDP sockets**, **System V shared memory (SHM)**, **System V semaphores**, **process management (`fork`/`execl`/`waitpid`)**, **pipes**, and **POSIX signals (`sigaction`)**, following the specification in `Enonce_ISY.pdf` (ISEN OS course).

### Current Status
- **All 15 GitHub issues (#1–#15) are closed**, including:
  - 11 PlantUML use-case diagrams (`.uml` + `.png` renders in `docs/uml/`).
  - Full client/server/group/display implementation across 4 executables.
  - **Issue #12**: Group merge (`FUS` / `RED`) with live client/display redirection.
  - **Issue #13**: Innovative features in `SHM_SRV` — circular message history replay on join (`HIS`), real-time group statistics (`STA` via `cmd` -> `stats`), and targeted private messages (`PRV` via `@pseudo <message>`).
- **Verified platforms**:
  - **macOS (Apple Clang / ARM64)**: `make clean && make` builds with **0 warnings** (`-Wall -Wextra -g -Iinclude`).
  - **Linux (`debian:bookworm-slim` / GCC)**: `docker compose build` compiles all 4 binaries with **0 warnings**, and the 5-container UDP/UNICAST test suite passes end-to-end.
- **IPC hygiene**: Clean `SIGINT` / `SIGTERM` shutdown detaches and removes all `IPC_PRIVATE` SHMs and semaphores (`ipcs -m -s` delta = 0).

---

## 2. Clean Directory Structure

```text
.
├── Makefile                     # Builds build/*.o and bin/{ServeurISY,GroupeISY,ClientISY,AffichageISY}
├── include/
│   └── Commun.h                 # Shared constants, UDP struct_message, SHM_SRV/SHM_Client layouts, static helpers
├── src/
│   ├── ServeurISY.c             # Main UDP server (:8000), owns SHM_SRV & sem_srv, forks GroupeISY
│   ├── GroupeISY.c              # Per-group UDP process (:8001+), relays MES/PRV/HIS/NOT/RED & serves LST/STA
│   ├── ClientISY.c              # Interactive CLI, owns SHM_Client & sem_cli, forks UDP receiver + AffichageISY
│   └── AffichageISY.c           # Group display process, reads SHM_Client via dedicated slot semaphore
├── config/
│   ├── serveur.conf             # Local server defaults (127.0.0.1:8000, MAX_GROUPE=10, MAX_MEMBRES=20, BASE_GROUPE_PORT=8001)
│   ├── client.conf              # Default local client config (Franck, port 6001)
│   ├── client_franck.conf       # Port 6001, LOGIN=Franck
│   ├── client_ludovic.conf      # Port 6002, LOGIN=Ludovic
│   ├── client_bertrand.conf     # Port 6003, LOGIN=Bertrand
│   └── client_sophie.conf       # Port 6004, LOGIN=Sophie
├── docker/
│   ├── serveur.conf             # Docker server config (172.28.0.10:8000)
│   ├── client_franck.conf       # Docker client (172.28.0.11:6001, TERMINAL=headless)
│   ├── client_ludovic.conf      # Docker client (172.28.0.12:6002, TERMINAL=headless)
│   ├── client_bertrand.conf     # Docker client (172.28.0.13:6003, TERMINAL=headless)
│   └── client_sophie.conf       # Docker client (172.28.0.14:6004, TERMINAL=headless)
├── Dockerfile                   # debian:bookworm-slim image, compiles with make, sets ISY_NO_TERMINAL=1
├── docker-compose.yml           # 5-service bridge network (172.28.0.0/24), stop_signal: SIGINT
├── docs/
│   └── uml/                     # All 11 PlantUML sources (UseCase*.uml) and PNG renders (UseCase*.png)
├── build/                       # Generated object files (build/*.o) — gitignored
├── bin/                         # Generated executables (bin/*) — gitignored
├── HOWTO/                       # Local ISEN OS course cheat sheet & TP examples — untracked & gitignored
├── README.md                    # User-facing build, config, local run, and Docker guide
├── CONCEPTION.md                # Technical architecture & protocol design specification
├── HANDOFF.md                   # This developer/agent handoff guide
├── Enonce_ISY.pdf               # Original project specification
├── LICENSE
└── .gitignore
```

> **Note on `HOWTO/`**: `HOWTO/` (including `HOWTO/anti_s_che_compl_te_syst_me_d_exploitation.md` and `HOWTO/TP/`) is a local class reference directory. It is listed in `.gitignore` and **must never be committed or tracked**.

---

## 3. Technical Architecture & IPC Contract

### 3.1 UDP Protocol (`struct_message` in `include/Commun.h`)

All UDP datagrams exchange `sizeof(struct_message)` bytes with fixed-size null-terminated strings:

| Field | Type / Size | Usage |
| :--- | :--- | :--- |
| `Ordre` | `char[MAX_ORDRE]` (`4`) | 3-char order code + `\0` |
| `Emetteur` | `char[MAX_NOM]` (`20`) | Sender login |
| `Texte` | `char[MAX_TEXTE]` (`100`) | Message body, error detail, or formatted listing |
| `Groupe` | `char[MAX_GROUPE_NOM]` (`32`) | Target group name (or source group in `ORDRE_FUS`) |
| `Cible` | `char[MAX_GROUPE_NOM]` (`32`) | Target user (`DEL`, `PRV`), moderator (`REJ` ACK), or dest group (`FUS`, `RED`) |
| `MotDePasse` | `char[MAX_MDP]` (`32`) | User password (`CON`) or group password (`CRE`, `REJ`) |
| `Ip` | `char[MAX_IP]` (`16`) | Client or server/group IPv4 string |
| `iPort` | `int` | Client UDP port (`CON`/`REJ`) or group UDP port (`CRE`/`REJ`/`RED`/`STA`) |
| `iMaxMembres` | `int` | Requested or configured group capacity (`MAX_MEMBRES_GRP` = 20) |
| `iCodeRetour` | `int` | `ISY_OK` (`0`) or `ISY_ERR_*` (`-1`..-`10`), or `iEstAction` flag in `ORDRE_HIS` |
| `iNbParticipants` | `int` | Active group member count (`LIS`, `REJ`, `STA`) |
| `iNbMessages` | `int` | Exchanged message count (`STA`) |

**Orders (`include/Commun.h`)**:
- **Client -> `ServeurISY` (`:8000`)**: `CON` (auth), `DEC` (disconnect & leave groups), `CRE` (create group + fork `GroupeISY`), `SUP` (delete group, moderator only), `LIS` (list active groups), `REJ` (join group, returns `iPort` `8001+slot`), `QUI` (leave group), `DEL` (`Delete <membre>`, ban + kick, moderator only), `FUS` (merge `Groupe` -> `Cible`, Issue #12).
- **Client <-> `GroupeISY` (`:8001+slot`)**: `MES` (public group chat), `LST` (`cmd` -> `list`), `STA` (`cmd` -> `stats`, Issue #13), `PRV` (`@pseudo <msg>`, Issue #13).
- **`GroupeISY` -> Client**: `MES` (broadcast), `NOT` (system notification), `HIS` (history replay on join, Issue #13), `PRV` (unicast private message), `RED` (merge redirect `src -> dst`, Issue #12).
- **Replies**: `ACK` (`ISY_OK`), `ERR` (`ISY_ERR_INCONNU` `-1`, `ISY_ERR_AUTH` `-2`, `ISY_ERR_EXISTE` `-3`, `ISY_ERR_INTROUVABLE` `-4`, `ISY_ERR_PLEIN` `-5`, `ISY_ERR_BANNI` `-6`, `ISY_ERR_DROITS` `-7`, `ISY_ERR_MDP_GROUPE` `-8`, `ISY_ERR_DEJA_MEMBRE` `-9`, `ISY_ERR_FUSION` `-10`). Also `ORDRE_CMD` (`"CMD"`) is defined in `Commun.h`.

### 3.2 Server-Side IPC: `SHM_SRV` + `sem_srv`

- Created by `ServeurISY` with `IPC_PRIVATE` (`0600`), passed to `GroupeISY` via `execl(..., szShmid, szSemid, szSlot, (char *)NULL)`.
- **Sibling resolution**: `ServeurISY` resolves `GroupeISY` relative to `argv[0]` (e.g., `./bin/ServeurISY` spawns `./bin/GroupeISY`), and defaults to `config/serveur.conf` (falling back to `serveur.conf` if needed).
- **Semaphore set (`NB_SEM_SRV = 1 + MAX_GROUPES_SRV` = 11)**:
  - `SEM_SRV_MUTEX` (`0`), initialized to `1`: guards every read/write on `SHM_SRV`.
  - `SEM_SRV_GRP_BASE + iSlot` (`1..10`), initialized to `0`: wakes/notifies group slot `iSlot` when `ServeurISY` pushes an action or sets `iServeurArret`.
- **`SHM_SRV` layout**:
  - Global fields: `iServeurArret`, `iMaxGroupes` (`<= MAX_GROUPES_SRV` = 10), `iNbGroupesActifs`, `iNbClientsActifs`.
  - `stClients[MAX_CLIENTS_SRV]` (`32`): active authenticated sessions (`cpNom`, `cpMotDePasse`, `cpIp`, `iPort`).
  - `stGroupes[MAX_GROUPES_SRV]` (`10`): each `GroupeSHM` holds `iActif`, `iPidGroupe`, `iPort`, `cpNom`, `cpModerateur`, `cpMotDePasse`, `iMaxMembres`, `iNbParticipants`, `iNbMessages`, `stMembres[MAX_MEMBRES_GRP]`, `cpBannis[MAX_BANNIS_GRP][MAX_NOM]`, `iArretDemande`, FIFO `stActions[MAX_ACTIONS_GRP]` (`ACT_EXCLURE`, `ACT_FUSIONNER`, `ACT_SUPPRIMER`, `ACT_REJ_HISTORIQUE`), and circular buffer `stHistorique[MAX_HISTORIQUE]` (`20` entries).
- **`GroupeISY` event loop**: uses `select()` with `SELECT_TIMEOUT_US` (`200000` us = 200 ms) on its UDP socket so it responds immediately to UDP datagrams while periodically draining `stActions` and checking `iServeurArret` / `iArretDemande` under `SEM_SRV_MUTEX`. All UDP sends happen **after** releasing `SEM_SRV_MUTEX`.

### 3.3 Client-Side IPC: `SHM_Client`, `sem_cli`, and `iReplyPipe[2]`

- **Sole-UDP-reader pattern (`iReplyPipe[2]`)**:
  - `ClientISY` creates `pipe(iReplyPipe)` before `fork()`.
  - The child receiver process (`boucleRecepteurUdp`) closes `iReplyPipe[0]` and is the **only** process calling `isy_recevoir_udp(iSock, ...)`.
  - Synchronous replies (`ORDRE_ACK`, `ORDRE_ERR`) are written via `clientPipeEcrire(iReplyPipe[1], &stMsg)` to the parent, which drains stale replies (`clientDrainerPipe`) and reads the response via `clientPipeLire()` (`select` timeout `CLIENT_REPLY_TIMEOUT_SEC = 5`).
  - Asynchronous stream events (`ORDRE_MES`, `ORDRE_NOT`, `ORDRE_HIS`, `ORDRE_PRV`, `ORDRE_RED`) are appended to `SHM_Client.stEvents[SHM_EVENT_BUF]` (`64`-slot ring buffer) with a monotonic `ulSeq = pstShm->ulNextSeq++`, and wake only the matching active `AffichageISY` slots.
- **Per-slot semaphore design (`NB_SEM_CLI = 1 + MAX_AFFICHAGES` = 17)**:
  - `SEM_CLI_MUTEX` (`0`), initialized to `1`: guards `SHM_Client`.
  - `SEM_CLI_SLOT_BASE + iSlot` (`1..16`), initialized to `0`: **dedicated wakeup bell per `AffichageISY` instance**. This prevents one `AffichageISY` terminal from stealing a semaphore wakeup meant for another joined group's terminal.
  - Each `AffichageISY` tracks its own `ulLastSeq` in `stSlots[iSlot]`, filters events matching `cpGroupeSuivi`, prints with `fflush(stdout)`, and exits cleanly when `iClientArret != 0`, `iFermerSlot != 0`, or on `SIGINT`/`SIGTERM` / `EIDRM` / `EINVAL`.
- **Binary & config resolution**: `ClientISY` resolves `AffichageISY` relative to `argv[0]` (`clientResoudreExeAffichage`) and defaults to `config/client.conf` (falling back to `client.conf`).

### 3.4 Issue #12 (`FUS` / `RED`) & Issue #13 (`HIS` / `STA` / `PRV`)

- **Group Merge (`ORDRE_FUS` / `ORDRE_RED`)**:
  - `ServeurISY` (`traiter_fus`) verifies both `src` and `dst` exist, `src != dst`, caller is `cpModerateur` of **both**, and `dst.iNbParticipants + non_banned_non_duplicate_src_members <= dst.iMaxMembres` (else `ISY_ERR_FUSION` / `ISY_ERR_DROITS`).
  - Transfers members into `dst`, pushes `ACT_FUSIONNER` onto `src`, sets `src.iArretDemande = 1`, decrements `iNbGroupesActifs`, and signals `SEM_SRV_GRP_BASE + iSrc`.
  - `GroupeISY(src)` sends `ORDRE_NOT` + `ORDRE_RED` (`Groupe = src`, `Cible = dst`, `Emetteur = dst.cpModerateur`, `iPort = dst.iPort`) to each member of `src`, then exits.
  - `ClientISY`'s `boucleRecepteurUdp` updates `stSlots[iSlot]` in place (`cpGroupe -> dst`, `cpModerateur -> dst.cpModerateur`, `iPortGroupe -> dst.iPort`) and wakes `AffichageISY`, which switches `cpGroupeSuivi` to `dst` without closing the window.
- **Circular History (`ORDRE_HIS`)**:
  - `GroupeISY` logs `MES` (`iEstAction = 0`) and `ACT_EXCLURE` (`iEstAction = 1`) into `stHistorique[MAX_HISTORIQUE]` (`20`).
  - `ServeurISY` (`traiter_rej`) pushes `ACT_REJ_HISTORIQUE` with the joining client's `(cpIp, iPort)` and wakes `GroupeISY`, which sends `ORDRE_HIS` datagrams (`iCodeRetour = iEstAction`) replayed by `AffichageISY` as `[Historique] ...`.
- **Real-Time Stats (`ORDRE_STA`)**:
  - `cmd` -> `stats` queries `GroupeISY` (`ORDRE_STA`), which reads `iNbParticipants`, `iMaxMembres`, `iNbMessages`, `iPort`, `cpModerateur` from `SHM_SRV` under `SEM_SRV_MUTEX` and returns a formatted `ORDRE_ACK`.
- **Private Messages (`ORDRE_PRV`)**:
  - Typing `@pseudo <text>` sends `ORDRE_PRV` (`Cible = pseudo`, `Texte = text`) to `GroupeISY`. `GroupeISY` validates sender & target membership, unicasts `ORDRE_PRV` only to `Cible` (rendered as `[Prive de <emetteur>] : <texte>`), and sends `ORDRE_ACK` to the sender.

---

## 4. Mandatory C & Portability Rules (`HOWTO/` + Codebase)

All code strictly follows the rules from `HOWTO/anti_s_che_compl_te_syst_me_d_exploitation.md` and cross-platform macOS/Linux requirements:

1. **Headers**: Always include `<sys/wait.h>` (never `<wait.h>`). All shared system headers live in `include/Commun.h`.
2. **SysV `union semun` portability**: Guard `union semun` with `#if defined(__linux__)` in `include/Commun.h` (macOS `<sys/sem.h>` already defines it). Always pass a full `union semun` struct (not a raw `int`) to `semctl(iSemid, iNum, SETVAL, stArg)` — required on macOS ARM64 (`isy_sem_setval`).
3. **`shmat` error check**: Always compare `shmat(...) == (void *)-1` (never `NULL` or dereferencing the pointer). Cast `shmat` return value (`(SHM_SRV *)`, `(SHM_Client *)`).
4. **Signals (`sigaction`)**: Install handlers via `isy_installer_signal(sig, handler, 0)` (with `sa_flags = 0`, **no `SA_RESTART`**) and update only `static volatile sig_atomic_t g_iStop = 0;` inside handlers so blocking calls (`recvfrom`, `fgets`, `semop`, `select`) interrupt cleanly on `SIGINT`/`SIGTERM`.
5. **`EINTR` handling**:
   - `isy_sem_op` (`isy_sem_p` / `isy_sem_v`), `isy_envoyer_udp`, `waitpid`, and pipe `select`/`read`/`write` loop on `errno == EINTR` (checking `g_iStop` where appropriate).
   - `isy_sem_p_intr` intentionally does **not** retry on `EINTR` so `AffichageISY` wakes immediately on `SIGINT`/`SIGTERM`.
6. **Error checks**: Check every syscall return value (`socket`, `bind`, `shmget`, `shmat`, `shmdt`, `shmctl`, `semget`, `semctl`, `semop`, `fork`, `pipe`, `open`, `dup2`, `sigaction`, `close`) and report failures with `perror(...)`.
7. **Buffer flushing before `fork()`**: Always call `fflush(stdout)` before `fork()` (and after interactive prompts/logs) so buffered `stdio` output is not duplicated in child processes.
8. **Pipe & IPC cleanup**: Close unused pipe ends immediately after `fork()`; wait on child PIDs (`waitpid`); call `shmdt()`, `shmctl(..., IPC_RMID, NULL)`, and `semctl(..., 0, IPC_RMID)` on exit.
9. **String safety & naming conventions**: Use `isy_copier_chaine` (guaranteed `\0` termination) and `normaliser_message`; follow Hungarian prefixes (`i` int/pid/fd/id, `cp` char*/char[], `st` struct, `p`/`pst` pointer, `sz` size_t, `ul` unsigned long, `UPPER_CASE` macros).
10. **Zero-warning compilation**: Compile with `gcc -Wall -Wextra -g -Iinclude`. Guard OS-specific variables (e.g., `#if defined(__APPLE__)` around `iStatus` in `clientLancerAffichage` in `src/ClientISY.c`) so both Clang (macOS) and GCC (Linux) emit 0 warnings.

---

## 5. Build, Local Testing, Docker Testing & IPC Checks

### 5.1 Build

```bash
make clean && make
```
- Compiles `src/*.c` into `build/*.o` and links `bin/ServeurISY`, `bin/GroupeISY`, `bin/ClientISY`, `bin/AffichageISY` with `-Wall -Wextra -g -Iinclude` (0 warnings).

### 5.2 Local Testing (GUI or Headless)

- **GUI mode** (opens `Terminal.app` on macOS or `xterm` on Linux):
  ```bash
  # Terminal 1
  ./bin/ServeurISY config/serveur.conf
  # Terminal 2+
  ./bin/ClientISY config/client_franck.conf
  ./bin/ClientISY config/client_ludovic.conf
  ```
- **Headless / automated mode** (no GUI windows spawned; `AffichageISY` writes to `/tmp/affichage_<login>_<groupe>.log`):
  ```bash
  ./bin/ServeurISY config/serveur.conf &
  ISY_NO_TERMINAL=1 ./bin/ClientISY config/client_franck.conf
  cat /tmp/affichage_Franck_<groupe>.log
  ```

### 5.3 Docker Multi-Container Testing

`Dockerfile` (`debian:bookworm-slim`) compiles `bin/*` with `make clean && make` and sets `ENV ISY_NO_TERMINAL=1`. `docker-compose.yml` creates bridge subnet `172.28.0.0/24` with static IPs:
- `serveur`: `172.28.0.10` (`docker/serveur.conf`)
- `client-franck`: `172.28.0.11` (`docker/client_franck.conf`)
- `client-ludovic`: `172.28.0.12` (`docker/client_ludovic.conf`)
- `client-bertrand`: `172.28.0.13` (`docker/client_bertrand.conf`)
- `client-sophie`: `172.28.0.14` (`docker/client_sophie.conf`)

```bash
docker compose build --no-cache
docker compose up -d serveur
docker compose run --rm client-franck
# In separate terminals:
docker compose run --rm client-ludovic
docker compose run --rm client-sophie
# Inspect headless display logs inside a running client container:
# /tmp/affichage_<login>_<groupe>.log
# Tear down network & containers cleanly (uses stop_signal: SIGINT):
docker compose down -v
```

### 5.4 Verifying Zero IPC Leaks (`ipcs -m -s`)

Always verify SysV shared memory and semaphore counts before and after test runs:

```bash
ipcs -m -s
```

- After stopping all `ClientISY` (`4 Quitter` or `SIGINT`) and `ServeurISY` (`SIGINT`), `ipcs -m -s` must show **no new segments or semaphore sets remaining** (delta = 0).
- If an unclean crash (`SIGKILL` / `kill -9`) leaves stale IPC objects, remove them by ID with `ipcrm -m <shmid>` / `ipcrm -s <semid>` (or `ipcrm -a` on Linux).

---

## 6. Git Conventions & Gotchas

- **Never commit**: `HOWTO/`, `.DS_Store`, `bin/`, `build/`, `*.o`, or legacy root binaries (`ServeurISY`, `GroupeISY`, `ClientISY`, `AffichageISY`). All are listed in `.gitignore`.
- **Makefile**: Recipes must use hard **tabs** (not spaces), include `-Iinclude`, and list `include/Commun.h` as a dependency for all `build/*.o` targets.
- **macOS vs Linux `AffichageISY` tracking**: Under macOS (`TERMINAL=auto`), `osascript` spawns `Terminal.app` and exits immediately, so `ClientISY` records `iPidAffichage = 0` and stops `AffichageISY` via `iFermerSlot = 1` + `SEM_CLI_SLOT_BASE + iSlot` rather than `waitpid`. In headless mode (`ISY_NO_TERMINAL=1` or Linux without `DISPLAY`) and under `xterm`, `iPidAffichage` holds the real child PID and is reaped with `waitpid`.
- **Scripted testing timing**: `ClientISY` uses `clientDrainerPipe()` before each request and `CLIENT_REPLY_TIMEOUT_SEC` (`5` s). When piping scripted commands to `ClientISY` via stdin, allow brief pauses between menu transitions so `GroupeISY` / `AffichageISY` processes finish initializing and writing logs.
