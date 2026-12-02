# BO1 Zombies

Black Ops 1 Zombies avec son moteur décompilé : les mods peuvent changer le moteur lui-même, pas seulement les
scripts et les cartes. Ce fork (branche `switch`) le fait aussi tourner en 64 bits sur Windows, Linux, OpenBSD et
Nintendo Switch, ajoute un serveur dédié et y apporte des cartes et des armes de Black Ops II.

![](images/1.webp)

![](images/2.webp)

> **Aucune donnée du jeu n'est fournie.** Chaque paquet se construit à partir de *votre* Black Ops (et de votre Black
> Ops II pour le contenu BO2). Gardez les paquets pour vos propres appareils et ne les publiez jamais.

Version anglaise : `README.md`. La référence complète et détaillée se trouve [plus bas](#référence-détaillée-readme-dorigine).

## Sommaire

- [Ce que vous obtenez](#ce-que-vous-obtenez)
- [Plateformes](#plateformes)
- [Pour commencer](#pour-commencer)
- [Contenu Black Ops II](#contenu-black-ops-ii)
- [Outils](#outils)
- [Compiler](#compiler)
- [Documentation](#documentation)
- [Référence détaillée (README d'origine)](#référence-détaillée-readme-dorigine)

## Ce que vous obtenez

- **Les dix cartes zombies et Dead Ops Arcade**, en solo ou en ligne.
- **Un serveur dédié** pour Windows et Linux. Les joueurs peuvent rejoindre une partie en cours, et jusqu'à 32
  peuvent jouer. Il a des commandes d'admin (`zm_god`, `zm_points`, `zm_perk`, `zm_round`...) et une console
  d'administration (`zmadmin`).
- **Un lanceur pour les joueurs** (`zmclient`). Il lance une partie solo avec des mods, rejoint des serveurs, ouvre
  un écran partagé en deux fenêtres et installe les fichiers du jeu depuis votre propre copie.
- **Des mods** qui se cumulent : horde, nightmare, MapKit, sans atouts, compteur de zombies, les armes de BO2, les
  armes doublées après le Pack-a-Punch, le hit marker, le Pack-a-Punch illimité, l'apparition plus rapide des zombies.
- **Des cartes de Black Ops II** : Nuketown, TranZit, Mob of the Dead et Buried, en cartes BO1 natives.
- **Infos speedrun** : les réglages qui changent une partie et un SHA-512 du programme et de ses zones, affichés à
  l'écran.

## Plateformes

| Plateforme | État | Notes |
|---|---|---|
| Windows 64 bits | jouable | le renderer D3D9 d'origine ; `Play.bat`, `zmclient.exe` |
| Windows 32 bits | build de référence | la disposition du jeu d'origine ; `Play.bat offline` sans Steam |
| Linux x86-64 | en cours | client OpenGL 4.3, serveur dédié et client sans affichage ; pas encore de son ni de manette |
| OpenBSD/amd64 | fonctionne | compilé depuis Linux ; joué sur une vraie machine avec ZmClient (OpenGL) ; Vulkan atteint le menu sur une Intel UHD 630 (anv) |
| Nintendo Switch 1 | homebrew jouable | `.nro` pour Atmosphère, deko3d ou OpenGL, menu de démarrage sur la console |

## Pour commencer

1. **Procurez-vous un paquet.** Construisez-le avec `tools/make_dist.sh` (voir [Paquets prêts à
   copier](#paquets-prêts-à-copier) plus bas). Une release GitHub contient les mêmes paquets, sans fichiers du jeu.
2. **Ajoutez vos fichiers du jeu.** Avec un paquet sans fichiers du jeu, la vue *Installation* de ZmClient les copie
   depuis votre installation de Black Ops et convertit les zones. Sur Switch,
   l'[installeur web](https://thaolia.github.io/bo1-zombies-enhanced-edition/) le fait dans le navigateur (Chrome ou
   Edge : directement sur la carte SD ; tout navigateur : un ZIP), sinon `Setup-Switch.bat` (Windows) ou
   `./setup_switch.sh` (Linux), fournis dans le paquet de la release, complète le dossier de la carte SD.
3. **Jouez.**
   - **Windows / Linux** : lancez `zmclient`, ou `Play.bat` / `play.sh`.
   - **Switch** : lancez le `.nro` en mode application (gardez R appuyé en lançant un jeu). Le menu de démarrage
     choisit la carte, le serveur à rejoindre, l'aide à la visée, le mode dieu, le kit de départ (points, courant,
     Pack-a-Punch, atouts), les graphismes, les commandes et les manettes. **+** lance la partie.
   - **Serveur** : `Server.bat [carte] [port]` ou `./server.sh [carte] [port]`, ou depuis ZmAdmin ou ZmClient avec
     n'importe quelle carte et n'importe quels mods (les cartes de BO2 aussi). Les joueurs le rejoignent avec
     `Play.bat net <adresse>:<port>`, depuis ZmClient ou depuis l'écran **Server** de la Switch ; ZmClient et la
     Switch demandent au serveur quels mods et quelle carte charger.

## Contenu Black Ops II

Extrait de votre propre Black Ops II avec `tools/bo2` (OpenAssetTools et un extracteur de monde) et mis dans les
paquets par `make_dist.sh --bo2` :

| Carte | Ce qui marche | Absent |
|---|---|---|
| Nuketown | toute la carte, ses props et la lumière précalculée de BO2, les braises, le feu, la fumée, les étincelles, les rayons de lumière, le brouillard et les nuages (effets de BO1 aux emplacements de BO2) ; les atouts et le Pack-a-Punch qui tombent du ciel, le couteau Bowie, les claymores et les Galvaknuckles (avec le mod bo2weapons) ; self-test 109/109 | les impacts des météores, l'eau |
| TranZit (classique) | portes, courant, atouts, Pack-a-Punch, barricades, le pont, le bus et la banque ; cendres, feu, fumée, brouillard, rayons de lumière et lueur des lampes (effets de BO1) ; l'interrupteur, le Pack-a-Punch et la turbine à construire, les portes de la turbine, des Denizens simplifiés (à retirer au couteau), le couteau Bowie et les claymores ; avec le mod bo2weapons, les Galvaknuckles, la grenade EMP, le Jet Gun et le bouclier à construire, et l'Avogadro dans son modèle de BO2 (tous simplifiés) | les attaques de l'Avogadro sur le bus et son orage, la lueur de la lave |
| Mob of the Dead | les blocs de cellules, les portes, les atouts, le Pack-a-Punch, la nacelle (en marche dès le début) ; feu, braises, brouillard, vapeur, rayons de lumière, étincelles, lueur des lampes (effets de BO1) | l'au-delà, l'avion, Brutus, les bougies |
| Buried | la ville, la grotte et le manoir, les atouts, le Pack-a-Punch ; le courant est allumé dès le début ; brouillard, rayons de lumière et leur poussière, vapeur, fumée, la lueur des lampes (effets de BO1) | Leroy, les fantômes, les énigmes du labyrinthe, les objets à construire |

Les armes de BO2 (les 36 armes de la boîte et leurs versions Pack-a-Punch) forment le mod `bo2weapons`. Dans la vue
Solo de ZmClient, les cartes s'appellent « Mapkit : … native (Black Ops II, monde BSP) ». Détails :
`docs/BO2_MAPS.md`, `docs/BO2_WEAPONS.md`.

## Outils

| Outil | Rôle |
|---|---|
| `tools/ffconv` | convertit les fastfiles de votre installation au format 64 bits et traduit les shaders (`--verify` vérifie chaque zone) |
| `tools/zmclient` | lanceur des joueurs : solo avec mods, serveurs, écran partagé, installation |
| `tools/zmadmin` | console d'administration du serveur : joueurs, partie, réglages, rcon, journal |
| `tools/make_dist.sh` | construit les paquets prêts à copier de chaque plateforme |
| `tools/bo2` | transforme une carte de Black Ops II en disposition MapKit et en carte BO1 native |
| `tools/dualwield` | construit le mod des armes doublées à partir de vos zones |
| `tools/unlimitedpap` | écrit le script du mod Pack-a-Punch illimité à partir de vos zones |
| `tools/switch_setup` | complète le dossier de la carte SD de la Switch depuis votre installation |
| `tools/server_status.py`, `tools/server_rcon.py` | interrogent un serveur, envoient des commandes rcon |

## Compiler

```sh
# zones : lues dans votre installation, jamais écrites dedans
build\ffconv\ffconv.exe --verify --game "C:\...\Call of Duty Black Ops" --out build\zones64

# Windows 64 bits
cmake --preset win64-msvc && cmake --build --preset win64-msvc-release      # puis Play.bat x64

# Linux
cmake --preset linux64-clang -DDXSDK_DIR=<SDK DirectX de juin 2010> && cmake --build --preset linux64-clang

# tous les paquets (bash, depuis WSL)
tools/make_dist.sh
```

La Switch se compile avec devkitPro (devkitA64, libnx), piloté par `make_dist.sh`. Les prérequis et toutes les
options sont dans la [référence détaillée](#référence-détaillée-readme-dorigine) et dans `docs/PORTING.md`.

## Documentation

| Question | À lire |
|---|---|
| Plan du portage, état, décisions | `docs/PORTING.md` |
| Organisation du portage en couches | `docs/ARCHITECTURE.md` |
| Backends du renderer | `docs/RENDERER.md` |
| Serveur dédié | `docs/SERVER.md` |
| Cartes / armes de Black Ops II | `docs/BO2_MAPS.md`, `docs/BO2_WEAPONS.md` |
| Mods | `mods/*/README.md`, `mods/mapkit/MAPKIT.md` |

---

## Référence détaillée (README d'origine)

Le README tel qu'il était avant ce résumé, conservé en entier.

### BO1 Zombies — portage Nintendo Switch 1

Ce dépôt est un fork de [`MisaDev4/bo1-zombies-decompiled`](https://github.com/MisaDev4/bo1-zombies-decompiled),
le moteur décompilé de Black Ops 1 Zombies sur PC. La branche `switch` le porte en homebrew Switch 1 (`.nro`,
AArch64, libnx).

#### Objectif v1
Zombies en solo hors-ligne sur les maps de base, sans mods ni réseau.

#### État
Travail en cours. Le plan par phases, l'avancement et les décisions sont dans `docs/PORTING.md`. L'architecture du
portage est dans `docs/ARCHITECTURE.md`, et le contrat du renderer (GL maintenant, deko3d possible plus tard) dans
`docs/RENDERER.md`.

#### Données du jeu
Aucun fichier du jeu n'est distribué. Il faut posséder Call of Duty: Black Ops sur Steam. Un convertisseur lancé
sur ton PC (`tools/ffconv`) transforme les fastfiles de ton install en format 64-bit pour le port, et traduit leurs
shaders en GLSL :

    cd tools/ffconv && cmake --preset ffconv && cmake --build --preset ffconv      # depuis WSL ou Linux, MinGW + python3-clang
    build\ffconv\ffconv.exe --verify --game "C:\...\Call of Duty Black Ops" --out C:\bo1zm

Il lit les zones de toutes les maps zombies (environ 3 Go) et écrit `zone\` et `shaders.pack` dans `--out`, jamais
dans l'install. `--verify` relit chaque zone écrite et la compare à l'originale. Tu copies ensuite le résultat sur la
carte SD, dans `sdmc:/switch/bo1zm/`.

#### Lancement sur Switch
Le jeu doit être lancé en mode application (title takeover : maintenir R en lançant un jeu). Le mode applet,
c'est-à-dire l'album, ne donne qu'environ 400 Mo de RAM.

Au lancement, un menu texte (en anglais) s'ouvre avant le jeu. On y choisit :
- une partie solo, ou un serveur dédié à rejoindre. La ligne **Server** ouvre son propre écran. On y active ou non
  la connexion, on y saisit l'adresse IP et le port du serveur avec le clavier de la console, et son nom de joueur.
  Une recherche sur le réseau local liste les serveurs trouvés (à l'ouverture de l'écran, ou à la demande) : A sur
  l'un d'eux remplit son adresse et son port.
  L'écran montre aussi l'adresse réseau de la console (`docs/SERVER.md`, « Joining from a Switch ») ;
- la map, parmi les 10 maps zombies et Dead Ops Arcade ;
- l'aim assist : activé ou non, avec ralentissement, verrouillage et visée auto ;
- le compteur de zombies à côté du tableau des scores (mod zinfo : zombies en vie et restants dans la manche),
  activé par défaut ;
- le **départ** (ligne *Start kit*) : un écran pour les points (de 1 000 à 100 000, au lieu des 500 du jeu), le courant mis dès le
  départ et les atouts donnés à l'arrivée sur la map en solo (mod admin). Un atout n'est donné que si la map a sa
  machine. Le même écran ajoute le hit marker (mod hitmarker), le Pack-a-Punch illimité (mod unlimitedpap, quand son
  script est sur la carte SD) et l'apparition plus rapide des zombies (mod spawnrate : de 2 à 10 fois, avec ou sans
  le sprint jusqu'aux barricades) ;
- le rendu (deko3d ou OpenGL), la résolution (720p, ou 540p / 480p pour plus de FPS, 540p conseillé en ligne : la console agrandit l'image à
  l'écran ; sous 720p, **FSR 1.0** ou **Arm ASR** (temporel, shaders qualité, équilibré ou performance, deko3d
  seulement) peut l'agrandir en 720p ou en 1080p (pour le dock) à la place, plus net que l'étirement de la console ;
  FSR 1.0 a cinq niveaux de netteté, ASR tourne sans accentuation. ASR coûte bien plus de temps GPU : à Kino, de 480p
  vers 720p, 30 FPS avec le GPU à 768 MHz (la fréquence du dock) et 20 FPS à 537 MHz, et le menu en avertit), la limite de FPS (30 ou 60), les ombres, la distance des props (normale, réduite ou
  courte : `r_lodScaleRigid` 1, 1,5 ou 2, les objets du décor dessinés plus simples et moins loin, pour plus de FPS
  sur les maps BO2 natives), le filtre de texture et le compteur FPS/batterie ;
- les infos speedrun (`bo1_runinfo`, aussi dans la vue Lancement de ZmClient) : les réglages qui changent une partie
  (mods, god mode, aim assist, kit de départ, timescale...) et un SHA-512 du programme et des zones chargées, en bas de
  l'écran de chargement (par défaut), ou aussi dans un coin en jeu ; le hash complet va dans le journal (lignes
  `runinfo:`), avec le SHA-512 du programme seul (celui de `sha512sum`). Il distingue des runs faites avec des fichiers différents ; il ne prouve rien, puisqu'un programme
  modifié peut afficher n'importe quel hash ;
- les **touches de la manette** (ligne *Button mapping*) : un écran liste chaque action du jeu (tirer, viser, sauter, recharger, grenade,
  couteau, sprint…) avec le bouton de la Switch qui la fait ; gauche/droite change le bouton, et l'action qui l'avait
  prend l'ancien, si bien qu'aucune action ne reste sans bouton. « Reset » remet les touches du jeu. Les
  menus du jeu suivent (valider = Sauter, retour = S'accroupir) ; le menu de départ, lui, garde toujours les boutons
  de la console, donc une erreur se corrige toujours là. Les sticks ne changent pas ;
- les manettes : la liste des manettes détectées, et l'écran de la Switch pour en connecter.

Les touches : croix pour choisir, gauche/droite pour modifier, A pour valider, **+** pour lancer la partie
directement sur la map (ou, avec un serveur, ouvrir le menu du jeu, qui rejoint alors le serveur tout seul), **−** pour
quitter. Dans les écrans du serveur, du départ et des touches, B revient au menu. Les choix sont gardés dans `sdmc:/switch/bo1zm/menu.cfg`. Au lancement, le
menu écrit `launch.cfg` (la ligne de commande du moteur) et `gfx.cfg` (le rendu). Le contenu facultatif de
`launch_extra.cfg` est ajouté à la ligne de commande, ce qui sert pour des options de diagnostic. Avec un fichier
vide `skip_menu` dans le même dossier, le jeu démarre sans menu, sur `launch.cfg` et `gfx.cfg` tels quels. C'est
pratique sur un émulateur.

En partie, quitter depuis le menu pause (Start, puis l'entrée qui quitte la partie) ferme proprement l'application et
ramène au menu homebrew, au lieu du menu principal de BO1 (`bo1_quitOnDisconnect`). HOME met toujours le jeu en pause
comme d'habitude. Les versions PC font de même depuis le 2026-11-24 (Échap, puis l'entrée qui quitte la partie, ferme
le jeu) ; pour retrouver le menu principal de BO1, désactiver « Quitter le jeu depuis le menu pause » dans la vue
*Config du jeu* de ZmClient (F5), qui écrit `seta bo1_quitOnDisconnect "0"` dans `players/config.cfg`. Un game over ne
ferme jamais le jeu.

#### Build PC d'origine
Les instructions upstream (Windows, MSVC x86, D3D9) sont dans `README.md`, `setup.ps1` et `Play.bat`.

#### Build hors-ligne sur PC
La build hors-ligne du port, sans Steam, Bink, NVAPI, DemonWare ni chat vocal, se joue déjà sur Windows avec les
fichiers copiés par `setup.ps1` : `cmake --preset win32-msvc-offline`, `cmake --build --preset
win32-msvc-offline-release`, puis `Play.bat offline`.

#### Build 64 bits (en cours)
Kino der Toten se charge et se joue une minute ; les parties plus longues ne sont pas encore testées. Cette build lit
des zones converties : `ffconv --verify --game <install> --out build\zones64`, puis `cmake --preset win64-msvc`,
`cmake --build --preset win64-msvc-release` et `Play.bat x64`.

#### Build Linux (en cours)
Sur Linux x86-64, le moteur tourne en serveur dédié, en client headless qui ne dessine rien, ou en client fenêtré
qui rend en OpenGL 4.3 core (clavier et souris ; pas encore de son ni de manette). `cmake --preset linux64-clang
-DDXSDK_DIR=<SDK DirectX de juin 2010>` puis `cmake --build --preset linux64-clang` (clang, Ninja, les fichiers de
développement de SDL2 et de GL (`libsdl2-dev`, `libgl-dev`), et python3-clang pour la vérification du layout des
zones). Il lit les mêmes zones converties. Lance-le depuis un dossier qui contient le programme, le
`localization.txt` de ton install, un dossier `zone` de zones converties et le `shaders.pack` du convertisseur :
`./BO1Zombies +set fs_b <install> +set fs_h <ce dossier> +devmap zombie_theater` pour le client fenêtré, avec `+set
bo1_headless 1` pour le serveur dédié (et `+set bo1_headless_client 1` pour le client headless).
`BO1_GFX_BACKEND=null` force le backend qui ne dessine rien, et `BO1_GL_DEBUG=1` écrit les messages de debug
d'OpenGL dans le log. Les zones converties avant le 2026-10-24 ont besoin d'un nouveau `shaders.pack` (relancer
`ffconv`).

Sur OpenBSD/amd64, le même build posix fonctionne aussi (joué sur une vraie machine OpenBSD, depuis ZmClient). Il se compile
en croisé depuis Linux avec une chaîne clang/lld pour OpenBSD dont le sysroot contient les sets officiels et le paquet
`sdl2` : passe son fichier CMake (`-DCMAKE_TOOLCHAIN_FILE=...`) et `-DSDL2_DIR=<sysroot>/usr/local/lib/cmake/SDL2`.
Les différences d'OS sont sous `#if defined(__OpenBSD__)` dans `src/platform/posix` (sysctl au lieu de `/proc`,
`funopen`, `getthrid`, pas d'affinité CPU) ; `src/platform/openbsd/include` remplace les en-têtes glibc absents
d'OpenBSD. Le backend Vulkan y est compilé aussi, à activer comme sous Linux (`BO1_GFX_BACKEND=vulkan`, ou « API
graphique » dans ZmClient) : il ouvre `libvulkan` au lancement, le build n'a donc besoin de rien de plus, et le joueur
de `vulkan-loader` et d'un pilote Mesa qui donne Vulkan 1.3 ; le jeu ajoute `/usr/X11R6/share/vulkan/icd.d`
(xenocara), que `vulkan-loader` ne parcourt pas. Sous Linux et OpenBSD, `r_mod_upscale`, `r_mod_upscaler`
et `r_mod_upscaleSharpness` (FSR 1.0, Arm ASR, SSAA, comme en win64) existent maintenant aussi : les lignes
« Agrandissement » de ZmClient y font effet (docs/VULKAN.md, étape 8).

#### Serveur dédié zombies (en cours, branche `server`)
C'est le même programme lancé avec `+set bo1_server 1`, sous Windows ou Linux : pas de fenêtre, écoute UDP sur toutes
les interfaces, réglages dans `server.cfg`. `Server.bat [map] [port]` et `./Server.sh [map] [port]` en lancent un
(chemins de `Server.sh` : variables `BO1_EXE`, `BO1_INSTALL`, `BO1_ZONES`, `BO1_SERVER` ; `Server.bat` et `Play.bat` lisent
aussi `BO1_INSTALL` et `BO1_ZONES` quand les fichiers du jeu ou les zones sont dans un autre worktree). Liste des maps :
`docs/SERVER.md`, section « Maps ». Les clients se connectent
avec `Play.bat net <adresse>:<port> [pseudo]` (ou `Launch.bat net 172.23.3.156:3074 Player2`), avec
`connect <adresse>:<port>`, ou tout seuls avec `+set cl_autoConnect <adresse>:<port>` dans un `launch.cfg` posé à côté
du programme, et `tools/server_status.py <adresse>` affiche la map et les joueurs.

Commandes admin, tapées dans la console du serveur (ou en rcon avec `tools/server_rcon.py <adresse> <mot de passe>
<commande>`, quand `rcon_password` est défini) ; `<joueur>` est un numéro, un pseudo ou `all` :
- `zm_god <joueur> [0|1]` (invincible), `zm_demigod`, `zm_notarget`, `zm_noclip` ;
- `zm_where`, tapée par n'importe quel joueur dans sa propre console, en solo aussi : la position et la distance de
  chaque zombie vivant, du plus proche au plus loin ;
- `zm_points <joueur> <montant>` (négatif pour retirer), `zm_setpoints <joueur> <montant>` ;
- `zm_perk <joueur> <perk ...|all>` : `jugg`, `revive`, `speed`, `doubletap`, `staminup`, `phd`, `deadshot`, `mulekick` ;
- `zm_revive <joueur>` (relève un joueur à terre ; un joueur mort est spectateur, c'est `zm_respawn`), `zm_down <joueur>`
  (met à terre sans tuer, pour tester le revive), `zm_kill <joueur>` (tue : directement spectateur),
  `zm_respawn <joueur>` (fait revenir un spectateur tout de suite) ;
- `zm_round <n>`, `zm_reset` (relance la map), `zm_map <map>`, `zm_mods "<mods>"` (change `fs_mods` et relance) ;
- `zm_admin` liste les joueurs et leur état ;
- réglages `zm_startpoints <n>` et `zm_startperks "<perks>"` : points et perks de départ de chaque joueur ;
  `zm_startpower 1` : le courant de la map est mis dès l'arrivée du premier joueur ; `zm_startpap 1` : un
  Pack-a-Punch toujours allumé est posé au point de départ des joueurs (au prochain chargement de la map) ;
  `zm_farrespawn <distance>` : un zombie plus loin que ça de tous les joueurs et qu'aucun ne voit est remplacé par un
  autre, près d'eux (0 : désactivé) ;
- `zm_jip_mode immediate|nextround` : un joueur qui rejoint une partie en cours joue tout de suite (par défaut, près
  des autres joueurs, avec les points de départ), ou reste spectateur jusqu'à la fin du round.
- `set sv_maxclients <n>` (dans `server.cfg`, avant la map ; 4 par défaut, 32 au plus) : plus de 4 joueurs. Le jeu n'a
  que 4 personnages : à partir du 5e, chaque nouveau joueur prend le personnage le moins pris (modèle, bras et voix).
  Les points de départ et la difficulté sont ceux d'une partie à 4.
- `set zm_debug_revive 1` : quand un joueur est à terre, le log dit pour chaque autre joueur quelle condition du revive
  passe ou bloque (distance, trigger, orientation, visée, touche utiliser).

Dans la console curses : F4 god, F5 revive, F6 respawn, F7 points, F8 kick, F10 reset (la commande s'écrit sur la
ligne, Entrée l'exécute), Tab affiche le log du joueur sélectionné.

Logs des clients : chaque client (PC et Switch) envoie son log console au serveur qu'il rejoint, en UDP sur le port de
jeu + 1 (3075 pour 3074, à ouvrir aussi dans le pare-feu). Le serveur écrit chaque partie d'un client dans
`<fs_h>/logs/<pseudo>_<date>-<heure>_<session>.log` (`build\server\logs\` avec `Server.bat`), depuis le lancement du
client, chargements compris ; les paquets perdus y sont marqués (`[netlog: lost N packets]`). `bo1_netlog 0` coupe
l'envoi côté client. Le côté script est le mod `mods/admin`, que le serveur ajoute toujours à `fs_mods`. Détails
(en anglais) : `docs/SERVER.md`.

Console d'administration : `tools/zmadmin` (Python et curses, compilée avec Nuitka en `zmadmin` / `zmadmin.exe` dans
les paquets). `zmadmin <adresse> -p <rcon_password>` pilote un serveur : vues Serveurs, Joueurs (une touche par
commande `zm_*`), Partie (round, courant, relance, map, mods), Réglages, Console rcon et Log. Dans la vue
Réglages, rien ne part avant le bouton **Sauvegarder** (ou Ctrl+S) : il envoie les commandes, relit chaque valeur et
marque ce qui est appliqué ou refusé ; chaque réglage est expliqué sous le formulaire, et `?` explique les touches
de chaque vue. Tout se fait au clavier ou à la souris (clic, double-clic, molette). Posée dans un dossier de `make_dist.sh`, elle lance aussi le serveur de ce dossier avec un mot de
passe rcon qu'elle garde, et suit son log en direct. Le serveur n'accepte qu'une commande rcon toutes les 0,5 s et
ne renvoie pas son log en rcon : à distance, les réponses `admin:` du mod ne s'affichent pas. Détails :
`tools/zmadmin/README.md`.

Lanceur du client : `tools/zmclient` (même famille de programme, `zmclient` / `zmclient.exe` dans les paquets). Vues
Jouer, Serveurs (favoris et serveurs du réseau local, avec leur état en direct), Solo (map, horde, nightmare/hell,
noperks, maps mapkit, zinfo, relance rapide : les drapeaux du lanceur `tools/mod-launcher.hta`, à l'identique ; points
et atouts de départ, courant dès le départ, donnés par le mod admin),
Lancement (nom, fenêtre, aide à la visée, serveur local), Config du jeu (`players/config.cfg` : souris, manette, FOV,
résolution, graphismes, touches), Dvars libres, Installation et Journal. Trois façons de jouer : en solo, en
rejoignant un serveur, ou en lançant le serveur du dossier puis en le rejoignant (ZmAdmin l'administre ensuite avec
le même mot de passe rcon). Dans ces deux derniers modes, l'écran partagé (vue Lancement) ouvre deux fenêtres du jeu
pour deux joueurs sur le même PC : clavier/souris + manette, ou deux manettes ; côte à côte ou l'une au-dessus de
l'autre. La vue Installation fait ce que fait `setup.ps1` : depuis votre Black Ops (Steam), elle
copie `localization.txt`, les `.iwd` et les vidéos, puis convertit les zones avec le `ffconv.exe` du paquet (wine
sous Linux). ZmClient s'ouvre en anglais : la première ligne de sa vue Launch (F4), « Language », le passe en
français, et les noms de vues ci-dessus sont alors ceux qu'il affiche. Détails : `tools/zmclient/README.md`.

Maps zombies de Black Ops II (expérimental, branche `bo2`) : `tools/bo2` extrait une map du Black Ops II du joueur
(avec un exporteur de monde et de collision ajouté à OpenAssetTools, GPL v3, compilé à part) et l'écrit en layout
MapKit sur une base Five vide : la collision d'origine de BO2, les zones, les départs, les zombies qui sortent du sol,
les pathnodes, les traversées, la boîte, les armes au mur, les atouts et le Pack-a-Punch. Nuketown Zombies tourne en
headless (l'auto-test y achète la boîte, tous les atouts, toutes les armes au mur et le Pack-a-Punch, et un zombie sort
de chacun de ses 36 points de sortie du sol pour rejoindre le joueur en suivant le graphe de nodes d'origine de BO2, en sautant
jusqu'aux étages des maisons et par-dessus ses clôtures et ses fenêtres) et s'affiche texturée avec
ses props et son monde éclairés par la lumière précalculée de BO2 (lightmaps, lampes et lumière des sommets), ses decals, son verre et son ciel ; ses props arrêtent les joueurs et les balles. TranZit vient de la même façon, en mode
classique : ses portes (celles du courant s'ouvrent avec le courant), Juggernog, Quick Revive, Speed Cola, Double Tap,
Stamin-Up (avec la zone d'Ascension chargée), le Pack-a-Punch et l'interrupteur aux places où BO2 les construit, ses
barricades (des planches que les zombies arrachent et que le joueur reconstruit), son pont et son
bus, qui fait la boucle par le dépôt, le diner, la ferme, la centrale et la ville en emportant les joueurs qui s'y
tiennent, attend à chaque arrêt portes ouvertes, sonne avant de repartir, roule portes fermées (un bouton gratuit près du
siège du chauffeur les ouvre quelques secondes, pour sauter entre deux arrêts) et vient à l'arrêt dont un joueur tire le
levier une fois le courant mis (les zombies n'y montent pas, et ses props ne sont pas encore éclairés),
et sa banque : dépôts et retraits aux coffres de la salle forte et casier à arme de la ferme, gardés d'une partie à l'autre. Détails :
`docs/BO2_MAPS.md`.
Nuketown tourne aussi comme une map BO1 native (expérimental, branche `bspnuked`) : `tools/bo2/bo2_bsp.py` écrit
son monde, ses props, sa collision et la lumière précalculée de BO2 dans une BSP de BO1, et
`+set bo1_bspworld maps/zombie_bo2nuked.d3dbsp` y joue le gameplay Nuketown de MapKit (l'auto-test passe 106
vérifications sur 106 ; les modèles ne sont pas encore éclairés). `make_dist.sh --bo2` l'empaquette et la vue Solo de
ZmClient la propose sous « Mapkit : Nuketown native (Black Ops II, monde BSP) ».


#### Paquets prêts à copier
`tools/make_dist.sh` (bash, depuis WSL) part d'un arbre de sources où `setup.ps1` a copié le jeu. Il produit dans
`build/dist` un dossier prêt à copier et une archive par plateforme :
- `BO1Zombies_windows/` (`.zip`) : le client et le serveur 64 bits, `zmclient.exe`, `zmadmin.exe`, `ffconv.exe` et `switch-tools\uam.exe` (plus bas). `Play.bat` lance le jeu, `Play.bat net
  <adresse[:port]> [nom]` rejoint un serveur, `Server.bat [map] [port]` lance un serveur. Les DLL d'exécution 64 bits
  sont incluses ;
- `BO1Zombies_linux/` (`.tar.gz`) : le client et le serveur Linux, `zmclient`, `zmadmin`, `ffconv.exe`, avec `play.sh` (`./play.sh net ...`),
  `server.sh [map] [port]` et `shaders.pack` ;
- `BO1Zombies_switch/` (`.zip`) : une arborescence de carte SD, `switch/bo1zm/` avec le `.nro`, `shaders.pack` et
  `shaders.dksh` ;
- `BO1Zombies_openbsd/` (`.tar.gz`), seulement sur demande (`tools/make_dist.sh openbsd`) : le client et le serveur
  OpenBSD/amd64, `BO1Zombies-8.0` (la version stable) et `BO1Zombies-current`, avec `play.sh` et `server.sh` (sh POSIX :
  ils prennent le programme du système qui tourne et montent la limite de mémoire), `shaders.pack` et `shaders.spv`. Il se compile
  avec la chaîne de [cross-compiler-openbsd](https://github.com/Thaolia/cross-compiler-openbsd)
  (`--openbsd-cross <préfixe>` ou `OPENBSD_CROSS` : le préfixe de son `install.sh`, avec les sysroots `8.0` et
  `current` et leur paquet `sdl2`). Son `zmclient` et son `zmadmin` sont des zipapps lancés par le Python d'OpenBSD
  (`pkg_add python%3`). Il n'y a pas de ffconv pour OpenBSD : le paquet OpenBSD `_nodata` prend les fichiers du jeu
  d'une installation Windows ou Linux faite avec ZmClient (son `README.txt` et son `LISEZMOI.txt` les listent).

Chaque paquet contient aussi les zones converties, les `main/*.iwd` et le `localization.txt` de l'install (plus
`main/video` sur PC), un `README.txt` (en anglais), sa copie française `LISEZMOI.txt` et un `VERSION.txt` (commit, date,
heure du lien du NRO). Avec `--no-game-data`, les paquets vont dans `BO1Zombies_<plateforme>_nodata/` sans aucun fichier
du jeu : le joueur installe ceux de windows et linux avec la vue Installation de ZmClient, depuis son propre Black Ops.
Celui de la Switch contient le `.nro`, `mods/` et les outils qui complètent son dossier de carte SD depuis
l'installation du joueur (`tools/switch_setup`) : `Setup-Switch.bat ["<installation>"]` sous Windows,
`./setup_switch.sh <installation>` sous Linux. Ils copient `localization.txt` et `main/*.iwd`, convertissent les zones
avec `ffconv` (par wine ou WSL sous Linux) et compilent `shaders.dksh` avec `uam` et `make_dksh_pack` (un `.exe` Nuitka
sous Windows, `python3` sous Linux ; `tools/uam/build.sh` construit les deux uam, `tools/switch_setup/build.sh` le
`.exe`). L'installeur web (`tools/webinstaller`, publié sur GitHub Pages par le workflow *Installer pages*) fait la
même chose dans le navigateur avec des builds WebAssembly de `ffconv` et `uam`, et prend le `.nro` et `mods/` dans le
paquet switch de la release la plus récente ; voir [tools/webinstaller/README.fr.md](tools/webinstaller/README.fr.md).

    tools/make_dist.sh                       # les trois
    tools/make_dist.sh switch linux          # une partie
    tools/make_dist.sh --no-build windows    # empaqueter l'existant, échouer si quelque chose manque ou est périmé

Sans `--no-build`, le script compile ce qu'il faut, en incrémental :
- le preset `win64-msvc` ;
- les programmes Linux et Switch dans `--work`, un dossier ext4 (`~/.cache/bo1zm-dist`) ;
- les zones converties, si elles manquent ou sont plus vieilles que les sources du convertisseur (`ffconv --verify`,
  puis `check_shader_pack.py`). Les anciennes zones restent en place tant que les nouvelles n'ont pas passé ces
  vérifications ;
- `shaders.dksh`, quand son `shaders.pack` a changé. Le script échoue si uam rejette un shader.

Autres options : `--out`, `--game`, `--zones`, `--dxsdk`, `--archive auto|zip|tar|none`, `--jobs` ; `--help` les
décrit. Les paquets contiennent vos propres fichiers de jeu : gardez-les pour vos appareils, ne les publiez pas.
`switch-tools\uam.exe`, dans le paquet Windows, est le compilateur de shaders hors ligne de deko3d. devkitPro ne le
fournit que pour Linux ; `tools/uam/build.sh` le compile pour Windows (MinGW-w64, uam v1.1.0). Avec Python 3, il
fait sous Windows le `shaders.dksh` d'un paquet Switch : `python switch-tools\make_dksh_pack.py shaders.pack
shaders.dksh --uam switch-tools\uam.exe`. Comme celui de devkitPro, son code peut varier d'une exécution à l'autre
(il dépend des adresses du tas), et Windows n'a pas de `setarch -R` pour le figer.

Sous wine, si le jeu plante ou reste sur un écran noir au démarrage dans le `xaudio2_7.dll` de wine (vu avec le wine
expérimental d'OpenBSD), un `launch.cfg` à côté de `BO1Zombies.exe` contenant `nosnd` l'évite : cet interrupteur
d'origine du jeu le fait démarrer sans aucun pilote son, comme un PC sans carte son.

##### Release sur GitHub

`.github/workflows/release.yml` compile les programmes des quatre plateformes sur les machines de GitHub et publie une release, « BO1 Zombies
Enhanced edition version <tag> », avec une archive par plateforme (`BO1Zombies_<tag>_windows.zip`, `_linux`,
`_switch`, et `BO1Zombies_<tag>_openbsd.tar.gz` : le système de base d'OpenBSD a tar, pas unzip), chacune le paquet
`_nodata`. Elle ne se lance qu'à la main : Actions, « Release », « Run workflow », avec le
tag à créer (par exemple `v0.1.0`). Elle télécharge le SDK DirectX de juin 2010 chez Microsoft, compile `win64-msvc`,
ZmClient et ZmAdmin (Nuitka) sous Windows, le programme Linux, `ffconv.exe` et ZmClient/ZmAdmin Linux sous Ubuntu, le
`.nro` dans le conteneur `devkita64` de devkitPro, les programmes OpenBSD 8.0 et -current avec cross-compiler-openbsd
(figé sur un commit ; le sysroot 8.0 est gardé en cache, celui de -current est téléchargé à chaque fois), puis empaquette le tout avec
`tools/make_dist.sh --no-build --no-game-data`, comme sur un PC. La release ne contient aucun fichier du jeu.

`--bo2 DIR` ajoute aussi aux paquets windows et linux votre propre extraction d'une map de Black Ops II
(`docs/BO2_MAPS.md`, « Running it »). Le script prend `DIR/mods/mapkit/layouts/bo2_*.json` et
`DIR/mods/mapkit/imports/`, et la vue Solo de ZmClient propose alors « Mapkit : Nuketown (Black Ops II) » et « Mapkit : TranZit (Black Ops II) »
(qui charge aussi la zone d'Ascension pour le Stamin-Up). Cette
extraction est une donnée du jeu : `--bo2` ne se combine pas avec `--no-game-data`. `--dualwield DIR` fait de même,
dans tous les paquets (Switch comprise), pour votre propre construction de `mods/dualwield` : le Pack-a-Punch double le
Ray Gun et le Thundergun. `tools/dualwield/dualwield_mod.py` la fait depuis les seules zones de votre jeu, ou depuis
votre copie du mod « Relaxing Dual Wield », qui ajoute le PPSh (`mods/dualwield/README.md`). Chaque paquet avec les
données du jeu reçoit aussi le script Pack-a-Punch de `mods/unlimitedpap`, écrit depuis votre `common_zombie_patch.ff`
par `tools/unlimitedpap/make_perks.py` (le script d'origine avec les 13 lignes changées par le mod ;
`mods/unlimitedpap/README.md`). Nuketown a plus de 2 000 props :
dans la vue Lancement de ZmClient, « Modèles affichés par image » à 4096 (`r_mod_sceneModels`) les dessine tous,
1024 (le jeu d'origine) laisse tomber les plus lointains.

Le NRO Switch est construit avec l'optimisation à l'édition de liens (LTO), et avec l'optimisation guidée par profil
(PGO) quand `~/.cache/bo1zm-pgo/switch` contient un profil (`--switch-pgo DOSSIER` en désigne un autre,
`--no-switch-pgo` construit sans) : `docs/PORTING.md`, « Switch PGO », explique comment en entraîner un sur la console
(`--switch-pgo-train` met le NRO d'entraînement dans le paquet). Un profil ne convient qu'aux sources compilées depuis
le dossier où il a été entraîné : si le miroir de `--work` est ailleurs, ou s'il n'y a pas de profil, le NRO est
construit sans PGO (un profil donné par `--switch-pgo` doit convenir, sinon le script s'arrête). Le VERSION.txt du
paquet nomme le profil, ou indique qu'il n'y en a pas.
