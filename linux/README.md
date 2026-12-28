# RenoDX HDR pour Longshot — Version Linux (Vulkan Layer)

Cette archive contient la version **Linux x86-64 native** de **RenoDX** pour **The Legend of Zelda: Ocarina of Time (Switch 2 / Longshot)**.
Elle n'a besoin **ni de ReShade, ni de Proton, ni de compilateur** : c'est une *Vulkan Implicit Layer* (`.so`) qui fait exactement le même travail que le `.addon64` Windows.

## Contenu de l'archive

| Fichier | Rôle |
| --- | --- |
| `libVkLayer_renodx_zelda_oot_longshot.so` | Couche Vulkan Linux (23 shaders intégrés + détection universelle + patch mémoire + garde anti double-conversion BT.709 ↔ BT.2020) |
| `VkLayer_renodx_zelda_oot_longshot.json` | Modèle de manifeste Vulkan (pour installation manuelle) |
| `renodx-longshot.ini` | Fichier de réglages par défaut (commenté) |
| `renodx-longshot-ctl.py` | Utilitaire en ligne de commande **et** interface web locale de curseurs en direct (Python 3 standard, zéro dépendance) |
| `install.sh` | Installation automatique sans `sudo` (dans votre dossier utilisateur) |
| `uninstall.sh` | Désinstallation propre (`--purge` supprime aussi les réglages et logs) |
| `README.md` | Ce guide |

## Prérequis

- Linux x86-64 avec `glibc >= 2.35` (Ubuntu 22.04+, Debian 12+, Arch, Fedora, SteamOS, Bazzite, etc.) et **Python 3** (déjà installé sur quasiment toutes les distributions).
- **Longshot Linux natif** (v3.0.0-rc.4 à v4.3.1 et suivantes grâce à la détection universelle).
- Un GPU compatible **Vulkan 1.3** avec `bufferDeviceAddress` (NVIDIA, AMD RADV, Intel ANV).
- **Réglage obligatoire dans Longshot** (touche **Inser** en jeu) :
  - **Display → HDR** : **`Native (the game's)`**
  - **Display → HDR → HDR tone mapper** : **`PsychoV35`**

*(RenoDX remplace le pipeline PsychoV35 natif. Si Longshot est sur `Expanded`, `Off` ou `Vanilla`, les shaders RenoDX ne sont pas exécutés.)*

---

## Installation rapide (1 commande, sans `sudo`)

1. Décompressez l'archive `.zip`.
2. Ouvrez un terminal dans le dossier extrait `renodx-zelda-oot-longshot-linux/` et lancez :

```bash
chmod +x install.sh uninstall.sh renodx-longshot-ctl.py
./install.sh
```

Ce script :
- copie `libVkLayer_renodx_zelda_oot_longshot.so` et `renodx-longshot-ctl.py` dans `~/.local/share/renodx-zelda-oot-longshot/`,
- crée le raccourci `~/.local/bin/renodx-longshot-ctl`,
- génère le manifeste `~/.local/share/vulkan/implicit_layer.d/VkLayer_renodx_zelda_oot_longshot.json` avec le bon chemin absolu,
- copie `renodx-longshot.ini` dans `~/.config/renodx-zelda-oot-longshot/` (sans écraser vos réglages existants),
- ajoute **`LONGSHOT_RENODX=1`** dans `~/.local/share/longshot/profiles/default/longshot_env.txt` si ce profil existe,
- vérifie les bibliothèques (`ldd`) et la détection Vulkan (`vulkaninfo --summary` s'il est installé).

### Si vous utilisez un profil personnalisé, portable ou Steam

- **Profil personnalisé / portable** (sans `install.sh` auto ou avec `--no-env`) :
  ```bash
  renodx-longshot-ctl enable-profile /chemin/vers/votre/profil
  ```
  (ou ajoutez simplement une ligne `LONGSHOT_RENODX=1` dans `longshot_env.txt` à côté de `profile.json`).
- **Via Steam** (options de lancement) :
  ```text
  LONGSHOT_RENODX=1 %command%
  ```
- **Lancement direct en terminal** :
  ```bash
  LONGSHOT_RENODX=1 ./Longshot ...
  ```

> La couche est **inactive** pour tous les autres jeux et applications tant que `LONGSHOT_RENODX=1` n'est pas défini.

---

## Installation manuelle (sans `install.sh`)

1. Copiez `libVkLayer_renodx_zelda_oot_longshot.so` où vous voulez (ex. `~/.local/share/renodx-zelda-oot-longshot/`).
2. Copiez `VkLayer_renodx_zelda_oot_longshot.json` dans `~/.local/share/vulkan/implicit_layer.d/`.
3. Ouvrez ce `.json` et remplacez `"./libVkLayer_renodx_zelda_oot_longshot.so"` par le **chemin absolu** vers votre `.so`.
4. Copiez `renodx-longshot.ini` dans `~/.config/renodx-zelda-oot-longshot/renodx-longshot.ini`.
5. Ajoutez `LONGSHOT_RENODX=1` dans le `longshot_env.txt` de votre profil Longshot.

---

## Activer le HDR sur Linux

Longshot active automatiquement le swapchain HDR10 (`VK_COLOR_SPACE_HDR10_ST2084_EXT`) dès que votre session bureau/compositeur expose un écran HDR :

- **KDE Plasma 6 (Wayland)** : *Paramètres système → Affichage et écran → Activer HDR*. (Sur Wayland natif, assurez-vous que le jeu tourne sous Wayland ou via Gamescope.)
- **GNOME 48+ (Wayland)** : *Paramètres → Écrans → HDR*.
- **Steam Deck OLED / SteamOS / Bazzite (Game Mode)** : HDR actif automatiquement si l'écran est HDR.
- **Gamescope** (optionnel sur n'importe quel bureau X11/Wayland) :
  ```bash
  gamescope --hdr-enabled -W 2560 -H 1440 -f -- env LONGSHOT_RENODX=1 ./Longshot
  ```
  *(Sur Steam Deck / SteamOS : `ENABLE_HDR_WSI=1` n'est généralement plus nécessaire dans les versions récentes de Gamescope, `--hdr-enabled` suffit.)*
- **GPU compatibles** :
  - **NVIDIA** (pilote propriétaire 555+ recommandé sur Wayland pour le HDR).
  - **AMD (RADV / Mesa)** : pleinement supporté (la détection universelle gère aussi les variantes `DenormFlushToZero` et cooperative matrix).
  - **Intel** : fonctionne pour le chemin PsychoV35 natif. Note : XeSS n'existe pas sur Linux dans Longshot.

---

## Régler RenoDX en direct (3 méthodes)

Sur Linux, il n'y a pas d'overlay ReShade à la touche *Home*. À la place, le fichier `~/.config/renodx-zelda-oot-longshot/renodx-longshot.ini` est **relu automatiquement en direct pendant le jeu** (~4 fois par seconde).

### 1. Interface web locale (recommandée, curseurs en direct)

Dans un terminal (ou depuis votre téléphone/tablette si vous y redirigez le port — par défaut elle écoute uniquement sur `127.0.0.1`) :

```bash
renodx-longshot-ctl ui
```

*(Si `~/.local/bin` n'est pas dans votre `PATH`, tapez `~/.local/bin/renodx-longshot-ctl ui`.)*

Cela ouvre une page sombre dans votre navigateur (`http://127.0.0.1:8787`) avec :
- la carte **Analyse HDR en direct (style Lilium)** : **Peak RGB (MaxCLL)**, pic max de la session (avec bouton *Reset pic*), **Peak Luminance Y**, **Moyenne (FALL)**, **Noir min**, `% > SDR` / `% Clipped`, barre **Gamut CSP** (`BT.709` / `DCI-P3` / `BT.2020`), **histogramme 16 barres en nits** (`0`–`4k+`), et boutons instantanés **`Normal` / `Heatmap Nits` / `Gamut CSP`**,
- tous les curseurs RenoDX regroupés par **Output**, **Grading**, **Effects**, **HDR Analysis**,
- le bouton **Preset Off (Vanilla A/B)** pour comparer instantanément avec le rendu Vanilla,
- le bouton **Reinitialiser tout**,
- le **Statut en direct** (`HDR10 (PQ BT.2020)` ou `scRGB (Linear FP16)`, adresse BDA, état Longshot `Native + PsychoV35`, alerte rouge en cas de mismatch AA/Upscaler, état des 7 passes),
- les boutons de **dump de shaders en 1 clic**,
- les dernières lignes du log en direct.

Options utiles :
- Sans ouverture auto du navigateur : `renodx-longshot-ctl ui --no-browser --port 8787`.
- **Suivre les pics en direct depuis un téléphone / second écran** sur le réseau local :
  ```bash
  renodx-longshot-ctl ui --host 0.0.0.0 --no-browser
  ```
  Puis ouvrez `http://<IP-de-votre-PC>:8787` sur votre téléphone (ne l'exposez pas sur Internet).

### 2. Analyse HDR en direct (style Lilium)

Contrairement à Windows, la couche Linux intègre nativement une analyse HDR GPU (sans ReShade ni compute shader externe) qui lit les pixels directement en sortie de `output_0x0B2E4ECA` / `0xC749AC23` :
- **Peak RGB (MaxCLL)** et **Noir min** mesurés sur **100 % des pixels** de l'image,
- **Peak Luminance Y**, **Moyenne (FALL)**, `% > SDR (203 nits)`, `% Clipped`, répartition **Gamut CSP** (`BT.709` / `DCI-P3` / `BT.2020`) et **histogramme 16 tranches en nits** (`0` à `4k+`) sur grille rapide sans impact perceptible sur les FPS,
- **2 overlays visuels en jeu** (1 clic dans l'UI web ou via `HdrAnalysisOverlay`) :
  - **`Heatmap Nits`** (`HdrAnalysisOverlay=1`) : carte thermique couleur par niveau de luminance (noir `0`, gris SDR `<=203`, cyan `203–400`, vert `400–600`, jaune `600–1 000`, orange `1 000–2 000`, rouge `2 000–4 000`, magenta `>4 000` / clipping),
  - **`Gamut CSP`** (`HdrAnalysisOverlay=2`) : carte de gamut (`BT.709` en gris neutre, `DCI-P3` en vert, `BT.2020` en bleu),
- **Zero surcoût** si vous voulez tout couper : réglez `HdrAnalysis=0` (ou décochez la case dans l'UI web).

En terminal :
```bash
renodx-longshot-ctl hdr             # Snapshot instantane des pics, gamut et histogramme
renodx-longshot-ctl hdr --watch     # Rafraichissement continu (0.3 s, Ctrl+C pour quitter)
renodx-longshot-ctl hdr-reset       # Remet a zero le pic max de la session
```

### 3. Ligne de commande (CLI)

```bash
renodx-longshot-ctl status                     # Etat en direct des 7 passes + resume HDR
renodx-longshot-ctl hdr --watch                # Analyse HDR en direct (style Lilium)
renodx-longshot-ctl hdr-reset                  # Reset du pic max de la session
renodx-longshot-ctl log -n 50                  # 50 dernieres lignes du log
renodx-longshot-ctl get                        # Affiche tous les reglages
renodx-longshot-ctl set ToneMapPeakNits 1200   # Change le pic HDR a chaud
renodx-longshot-ctl set HdrAnalysisOverlay 1   # 0=Off, 1=Heatmap Nits, 2=Gamut CSP
renodx-longshot-ctl set HdrAnalysis 0          # Desactive l'analyse HDR (zero surcout)
renodx-longshot-ctl set ColorGradeExposure 1.1
renodx-longshot-ctl preset-off on              # Bascule en Vanilla (A/B)
renodx-longshot-ctl preset-off off             # Revient en PsychoV35 HDR
renodx-longshot-ctl reset                      # Remet les valeurs par defaut
```

### 4. Éditer directement le fichier `.ini`

Éditez `~/.config/renodx-zelda-oot-longshot/renodx-longshot.ini` avec n'importe quel éditeur de texte : dès que vous sauvegardez, le jeu applique les nouveaux réglages.

### Tableau des réglages

| Clé | Plage | Défaut | Rôle |
| --- | --- | --- | --- |
| `PresetOff` | `0` / `1` | `0` | Comparaison rapide A/B (`1` = Vanilla) |
| `ToneMapPeakNits` | `48` – `4000` | `1000` | Pic lumineux de votre écran (nits) |
| `ToneMapGameNits` | `48` – `500` | `203` | Blanc de référence du jeu (nits) |
| `ToneMapUINits` | `48` – `500` | `203` | Luminosité des menus / HUD (nits) |
| `GlobalColorSpace` | `0` / `1` / `2` | `1` | `0` Vanilla, `1` BT709, `2` DCI-P3 |
| `ToneMapTypeV3` | `0` / `1` | `1` | `0` Vanilla, `1` PsychoV35 |
| `MidgrayMatching` | `0` / `1` | `1` | `0` Render, `1` Vanilla |
| `VanillaSlope` | `0` / `1` | `1` | `0` Off, `1` On |
| `ColorGradeConeContrast` | `0` – `100` | `50` | Pente tonale |
| `FxGameHueClip` | `0` – `100` | `50` | Émulation du clip de teinte |
| `ColorGradeExposure` | `0.0` – `2.0` | `1.0` | Exposition (`x`) |
| `ColorGradeHighlights` | `0` – `100` | `50` | Hautes lumières |
| `ColorGradeShadows` | `0` – `100` | `50` | Ombres |
| `ColorGradeContrast` | `0` – `100` | `50` | Contraste |
| `ColorGradeSaturation` | `0` – `100` | `50` | Saturation |
| `FxLocalExposure` | `0` – `100` | `0` | Exposition locale (Vanilla uniquement) |
| `FxBloom` | `0` – `100` | `50` | Intensité du bloom |
| `DebugAAStrength` | `0` – `100` | `0` | Force de l'AA (`0` recommandé) |
| `HdrAnalysis` | `0` / `1` | `1` | Analyse HDR en direct (`0` = désactivée, zéro surcoût) |
| `HdrAnalysisOverlay` | `0` / `1` / `2` | `0` | Overlay en jeu : `0` Off, `1` Heatmap Nits, `2` Gamut CSP |

---

## Vérifier que tout fonctionne

Pendant que le jeu tourne :

```bash
renodx-longshot-ctl status
```

Vous devez voir :
- `Output: HDR10 (PQ BT.2020)` *(ou `scRGB (Linear FP16)` selon le swapchain exposé par le jeu/compositeur)*
- `Settings buffer: active (0x...)`
- `Longshot HDR: Native + PsychoV35`
- Une section `--- HDR Analysis ---` avec vos mesures en direct (`Peak RGB (MaxCLL)`, `Peak Y`, `FALL`, `Min`, `Gamut`)
- Les passes actives en `exact 0x...`, `universal 0x... -> 0x...`, `patched 0x... (... ops)` ou (si une future mise à jour Longshot gère déjà le BT.2020 nativement) `native wide-gamut 0x... (skipped)`.

Fichiers générés dans `~/.config/renodx-zelda-oot-longshot/` :
- `renodx-longshot.log` : journal détaillé de la session.
- `renodx-longshot-status.txt` et `renodx-longshot-status.json` : statut temps réel + métriques HDR Analysis.
- `renodx-dump-once/` : shaders dumpés (si vous utilisez le dump).

---

## Dump de shaders (en cas de future mise à jour problématique)

Vous pouvez déclencher un dump de 3 façons :
- **Boutons** dans `renodx-longshot-ctl ui` (*Armer prochain lancement (1x)*, *Annuler*, *Dumper maintenant*, *Arreter*).
- **CLI** :
  ```bash
  renodx-longshot-ctl dump-once     # arme 1 seul dump au prochain lancement (auto-desactive ensuite)
  renodx-longshot-ctl dump-cancel   # annule avant relance
  renodx-longshot-ctl dump-now      # demarre immediatement en jeu
  renodx-longshot-ctl dump-stop     # arrete immediatement
  ```
- **Méthode manuelle** : créez un dossier `renodx-dump/` à côté de l'exécutable `longshot-game` (ou dans `~/.config/renodx-zelda-oot-longshot/renodx-dump/`).

Les fichiers `.spv` non remplacés sont enregistrés dans `~/.config/renodx-zelda-oot-longshot/renodx-dump-once/` (ou à côté de l'exécutable si le drapeau y a été placé).

---

## Dépannage

- **Désactiver temporairement sans désinstaller** :
  ```bash
  DISABLE_RENODX_LONGSHOT=1 ./Longshot ...
  ```
- **Vérifier que Vulkan voit bien la couche** :
  ```bash
  LONGSHOT_RENODX=1 vulkaninfo --summary | grep -i renodx
  ```
  Elle doit afficher `VK_LAYER_RENODX_zelda_oot_longshot`.
- **Longshot tourne avec `HOS_SANDBOX=1` ?**
  Dans le sandbox, le jeu ne peut pas lire `~/.config/`. Définissez un dossier accessible au jeu via `RENODX_LONGSHOT_DIR=/chemin/autorise` (ou lancez sans `HOS_SANDBOX=1`).
- **Le statut affiche `Output: SDR (HDR inactif)` ?**
  Vérifiez que le HDR est activé dans votre bureau/compositeur (KDE/GNOME/Gamescope) **et** que Longshot est sur `Display → HDR = Native (the game's)`.
- **Le statut affiche `mode=..., tone_mapper=...` ?**
  Allez dans le menu **Inser** de Longshot : `Display → HDR = Native (the game's)` et `HDR tone mapper = PsychoV35`.
- **Variables d'environnement avancées** :
  - `RENODX_LONGSHOT_DIR` : change le dossier de config/logs/statut/dumps.
  - `RENODX_LONGSHOT_CONFIG` : change uniquement le chemin du fichier `.ini`.

---

## Désinstallation

```bash
./uninstall.sh          # retire la couche et la CLI, garde vos reglages
./uninstall.sh --purge  # supprime aussi ~/.config/renodx-zelda-oot-longshot
```
