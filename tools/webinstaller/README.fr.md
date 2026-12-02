# Installeur web pour la Switch

Une page web qui complète le dossier de la carte SD de la Switch depuis le Black Ops (PC) du joueur, sans rien
installer. Elle fait le même travail que `tools/switch_setup` (`Setup-Switch.bat`, `setup_switch.sh`), mais dans le
navigateur. Les fichiers du jeu ne quittent jamais la machine du joueur : les convertisseurs tournent dans la page en
WebAssembly, et le site ne contient aucun fichier du jeu.

La page est publiée sur <https://thaolia.github.io/bo1-zombies-enhanced-edition/> par le workflow *Installer pages*
(`.github/workflows/installer-pages.yml`). English: [README.md](README.md).

## Ce que fait la page

1. Le joueur choisit son dossier Black Ops (celui qui contient `BlackOps.exe`). La page y vérifie la présence de
   `localization.txt`, d'au moins un `main/*.iwd` et de `zone/<langue>/*.ff`.
2. Il choisit où écrire :
   - **Install to folder** (Chrome, Edge) : un dossier, normalement la racine de la carte SD. La page y écrit
     `switch/bo1zm/`.
   - **Save as ZIP** (tout navigateur) : un ZIP64 écrit au fil de l'eau, qui contient `switch/bo1zm/`. Il passe par
     `showSaveFilePicker` quand le navigateur l'a, sinon par un téléchargement en streaming via un service worker
     (`sw.js`).
3. La page écrit, dans l'ordre de `setup_switch.ps1` :
   1. `localization.txt` et `main/*.iwd`, copiés ;
   2. `zone/<dir>/*.ff`, les zones zombies converties par **ffconv** (`ffconv-worker.mjs`). Une seule instance sert
      à toute l'installation, si bien que les shaders de toutes les zones se retrouvent dans un même pack. L'option
      *Verify*, cochée par défaut, fait comme `ffconv --verify` : elle refait la conversion inverse de chaque zone et
      la compare à la zone d'origine ;
   3. `shaders.pack` ;
   4. `shaders.dksh` : chaque shader est compilé par **uam** (`uam-worker.mjs`, un pool de workers avec une instance
      uam neuve par shader, sur une seule mémoire par worker), puis le tout est assemblé par `dkshpack.mjs`, comme le
      fait `make_dksh_pack.py` ;
   5. les fichiers de la release (`release.mjs`) : le `.nro`, `mods/` et `main/playlists_sp.info`, le `.nro` en
      dernier.

   Une zone en échec ou un shader rejeté par uam arrête l'installation avant l'écriture du `.nro` : un dossier
   incomplet n'a donc rien à lancer. Un fichier de 4 Go ou plus est refusé (limite de FAT32).

Le paquet de la release est le `BO1Zombies_<tag>_switch.zip` d'une release GitHub. Il est recopié sur le site sous
`release/BO1Zombies_switch.zip`, car la page ne peut pas lire un autre domaine. Avant qu'il soit servi,
`check-release.mjs` le vérifie avec le lecteur de la page elle-même : il doit contenir un `.nro` intitulé
« BO1 Zombies » sous `switch/bo1zm/`, et rien qui vienne du jeu (zones, `.iwd`, `.iwi`, `shaders.*`,
`localization.txt`, ni le script `unlimitedpap` généré).

## Fichiers

| Fichier | Rôle |
|---|---|
| `index.html`, `style.css`, `app.js` | la page et son déroulement |
| `ffconv-worker.mjs` | pilote `generated/ffconv.mjs` (zones lues via WORKERFS, écrites en MEMFS) |
| `uam-worker.mjs`, `uam-compiler.mjs` | compilent un shader à la fois avec `generated/uam.mjs` |
| `dkshpack.mjs` | lit `BO1GLSL1` (`shaders.pack`), écrit `BO1DKSH1` (`shaders.dksh`) |
| `release.mjs` | lit le ZIP de la release (stored ou deflate), vérifie le `.nro` |
| `zip-writer.mjs` | l'écrivain ZIP64 en streaming (entrées stored, data descriptors) |
| `sw.js` | le service worker derrière le téléchargement en streaming |
| `build.py` | construit `generated/` (ffconv et uam en WebAssembly) |
| `serve.py` | sert la page et une release sur cette machine, comme le site |
| `check-release.mjs` | vérifie un paquet de release avant de le servir |

`generated/` et `release/` sont des sorties de build (`.gitignore`).

## Construire et essayer

Il faut :
- [emsdk](https://emscripten.org/docs/getting_started/downloads.html) 4.0.20, activé ;
- python3 avec les bindings clang et mako ;
- meson, ninja, bison et flex ;
- MinGW-w64 (les tables de layouts analysent les structs i686) ;
- les en-têtes du DirectX SDK de juin 2010 ;
- Node 18 ou plus récent.

Sous WSL2, lancez la construction depuis une copie de l'arbre sur ext4.

    source ~/emsdk/emsdk_env.sh
    python3 tools/webinstaller/build.py [--dxsdk DIR]
    python3 tools/webinstaller/serve.py [--release-zip BO1Zombies_<tag>_switch.zip] [--port 8000]

Ouvrez ensuite <http://127.0.0.1:8000/>. Sans `--release-zip`, `serve.py` télécharge le paquet switch de la release
publiée la plus récente.

## Comment on s'assure que les builds WebAssembly sont fidèles

- **ffconv** (preset `ffconv-wasm`, `tools/ffconv/CMakeLists.txt`) est le même code que `ffconv.exe`, compilé à
  travers le shim posix pour `wasm32-unknown-emscripten`.
  - Son build lance `layouts.py --check-wasm32`. Les 241 types retail lus dans les zones doivent avoir exactement le
    même layout en wasm32 qu'en i686, la référence d'où les tables sont générées. Sinon, le build échoue.
  - Sur une installation complète, il écrit les mêmes 65 zones que `ffconv.exe --verify --game`, octet pour octet,
    et le même `shaders.pack`. Pour ce dernier, `ffconv.exe` compile MojoShader avec les calculs flottants en SSE
    (voir `docs/PORTING.md`).
  - `tests/webinstaller/ffconv_node.mjs` le lance sous Node sur une installation, pour comparer.
- **uam** (`tools/uam/build.sh wasm`, en v1.1.0 comme les uam Windows et Linux) crée une instance neuve par shader à
  partir d'un module compilé une seule fois : deux exécutions donnent donc les mêmes octets. Sous Node, il a compilé
  les 13 704 shaders sans en rejeter aucun (219 s, 7 workers).
  - Les instances d'un même worker partagent une seule mémoire, remise à zéro avant chaque shader. Avec une mémoire
    par instance, Edge manquait d'espace d'adressage (« Cannot allocate Wasm memory for new instance »).
  - La mémoire partagée donne les mêmes octets que des mémoires neuves (vérifié sur 200 shaders, avec un worker et
    avec sept).
  - Comme avec `uam.exe`, une partie des shaders diffèrent de quelques octets de ceux de l'uam Linux natif, à taille
    égale, parce que la sortie d'uam dépend de ses adresses de tas. Seule la console peut trancher.
- `tests/webinstaller/modules_test.mjs` teste le lecteur de release, l'écrivain ZIP64 (avec `--big`, une entrée de
  4,5 Go) et l'écrivain DKSH (octet pour octet contre le pack de `make_dksh_pack.py`).
- `tests/webinstaller/dksh_node.mjs` compile un `shaders.pack` avec le pool de workers sous Node.

## Publication

Le workflow *Release* republie le site tout seul une fois la release créée : son job `pages` appelle
`installer-pages.yml` avec le tag de la release, et la page installe donc toujours la release la plus récente.
*Actions > Installer pages > Run workflow* le lance à la main, avec un tag plus ancien si besoin. La source Pages du
dépôt doit être réglée sur *GitHub Actions* ; sinon le job `pages` échoue, sans toucher à la release. Le workflow :
- construit `generated/` ;
- télécharge le paquet switch de la release et le vérifie ;
- refuse tout site qui contiendrait un fichier du jeu ;
- puis déploie.

La page donne aussi un lien vers chaque paquet de cette release (Windows, Linux, Switch, OpenBSD) :
`release/info.json` les liste avec les adresses de téléchargement de GitHub. Seul le paquet switch est recopié sur le
site, les autres restent sur GitHub. Une branche `gh-pages` contenant les archives ferait la même chose, mais chaque
clone du dépôt les téléchargerait.

L'architecture (une page qui convertit dans le navigateur, un service worker pour le ZIP en streaming, la release
recopiée sur le même domaine) reprend celle de l'installeur
d'[OpenBLOPS-NX](https://github.com/HDErick/OpenBLOPS-NX). Aucune ligne de son code n'est reprise ici.
