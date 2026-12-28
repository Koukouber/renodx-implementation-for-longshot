# dlssg-open pour Longshot (Linux x86-64 — RTX 3000)

Cette archive contient une version **précompilée et prête à l'emploi** (sans compilateur ni `sudo`) de **[dniminenn/dlssg-open](https://github.com/dniminenn/dlssg-open)** (`native/`, commit `1ab86b9`, licence MIT), adaptée pour **Longshot Linux natif** et compatible avec la couche **RenoDX HDR Linux**.

> **Aucun fichier propriétaire NVIDIA n'est inclus** dans cette archive. Les bibliothèques `libnvidia-ml.so.1` et `libVkLayer_dlssg_open.so` agissent uniquement en mémoire (sans modifier le pilote ni les fichiers NGX sur le disque).

## Contenu de l'archive

| Fichier | Rôle |
| --- | --- |
| `libnvidia-ml.so.1` | Shim NVML (répond à `nvmlDeviceGetArchitecture` pour `libnvidia-ngx.so` et `libnvidia-ngx-dlssg.so` uniquement ; tout le reste passe vers votre vraie bibliothèque NVIDIA) |
| `libVkLayer_dlssg_open.so` | Couche Vulkan `VK_LAYER_DLSSG_OPEN_cubin` (réécrit le `.target` PTX vers `sm_86` et sélectionne les noyaux `sm_86` déjà présents dans le runtime `310.x`) |
| `VkLayer_dlssg_open.json` | Modèle de manifeste Vulkan (inactif tant que `DLSSG_OPEN_ENABLE=1` n'est pas défini) |
| `dlssg-open-longshot` | Script de lancement prêt à l'emploi (préserve `LONGSHOT_RENODX`) |
| `dlssg-open-check` | Outil de diagnostic (pilote, dépendances, Vulkan, coexistence RenoDX, runtime NGX `310.x`) |
| `install.sh` / `uninstall.sh` | Installation / désinstallation dans votre dossier utilisateur (sans `sudo`) |
| `LICENSE` | Licence MIT d'origine |
| `README.md` | Ce guide |

## Prérequis

- **Linux x86-64** avec `glibc >= 2.34` (Ubuntu 22.04+, Debian 12+, Arch, Fedora, SteamOS, Bazzite, etc.).
- **GPU NVIDIA RTX 3000 (Ampere, `sm_86`)** *(RTX 2000 Turing non testé en amont : vous pouvez essayer `DLSSG_OPEN_RETARGET_SM=75`)*.
- **Pilote NVIDIA Linux récent** (testé en amont sur **`615.78.08` `nvidia-open`**).
- **Longshot Linux natif** compilé avec le module optionnel **NVIDIA DLSS** activé, et un runtime **`libnvidia-ngx-dlssg.so` en version `310.x`** présent dans un chemin **100 % ASCII** (`ngx/` du jeu ou `~/.local/share/longshot/ngx/`).
  *(Les anciens runtimes `3.x` ont un PTX chiffré et ne peuvent pas être adaptés.)*

---

## Installation (1 commande, sans `sudo`)

1. Décompressez l'archive `.zip`.
2. Ouvrez un terminal dans le dossier `dlssg-open-longshot-linux/` et lancez :

```bash
chmod +x install.sh uninstall.sh dlssg-open-longshot dlssg-open-check
./install.sh
```

Ce script :
- détecte automatiquement votre vraie bibliothèque 64-bit `libnvidia-ml.so.1` (et crée le lien `libdlssg_real_nvml.so`),
- installe les fichiers dans `~/.local/share/dlssg-open-longshot/`,
- crée le manifeste `~/.local/share/vulkan/implicit_layer.d/VkLayer_dlssg_open.json`,
- ajoute les commandes `dlssg-open-longshot` et `dlssg-open-check` dans `~/.local/bin/`,
- lance une vérification automatique (`dlssg-open-check`).

> Si votre distribution place `libnvidia-ml.so.1` dans un chemin inhabituel :
> ```bash
> REAL_NVML=/chemin/vers/libnvidia-ml.so.1 ./install.sh
> ```

---

## Lancer Longshot avec DLSS Frame Generation

### En terminal (recommandé)
```bash
# Détection automatique de la dernière version dans ~/.local/share/longshot/versions/*/Longshot
dlssg-open-longshot --auto

# Ou en précisant le binaire Longshot
dlssg-open-longshot ~/.local/share/longshot/versions/<version>/Longshot
```

### Avec la couche RenoDX HDR Linux
Les deux couches n'interceptent pas les mêmes fonctions Vulkan et cohabitent sans conflit :
```bash
# Si LONGSHOT_RENODX=1 est déjà dans longshot_env.txt de votre profil :
dlssg-open-longshot --auto

# Sinon, passez la variable directement :
LONGSHOT_RENODX=1 dlssg-open-longshot --auto
```

### Via Steam (options de lancement)
```text
dlssg-open-longshot %command%
```
ou avec RenoDX :
```text
LONGSHOT_RENODX=1 dlssg-open-longshot %command%
```

> **Astuce AppImage / Launcher** : si le launcher AppImage réinitialise `LD_LIBRARY_PATH` avant de lancer le jeu, lancez directement le binaire `Longshot` de votre dossier version (ou `builds/default/longshot-game`) via `dlssg-open-longshot`.

*(La couche reste totalement inactive pour tous les autres jeux et applications tant que `DLSSG_OPEN_ENABLE=1` n'est pas défini.)*

---

## Réglages dans le menu de Longshot (touche `Inser` ou `F1`)

1. **Graphics → Upscaler** : **`NVIDIA DLSS`** (Preset **K** ou **DLAA**).
2. **Graphics → Game frame rate cap** : **`60`** *(recommandé ; au-delà de 60 natif, certains boss/cinématiques peuvent bugger)*.
3. **Display → Frame generation** : **`Fixed`** (**`2x`**) ou **`Auto`**.
4. **Display → Frame generation by** : **`DLSS FG`**.

### Limites connues
- **`2x` uniquement** sur Linux natif avec RTX 3000 (1 image générée entre 2 images réelles ; `3x`/`4x` non disponibles).
- **Mémoire vidéo (VRAM)** : la FG alloue ses propres tampons GPU (large marge sur une RTX 3090 24 Go).
- **DLSS Super Resolution** garde ses noyaux Ampere natifs (par défaut, seul `libnvidia-ngx.so` et `libnvidia-ngx-dlssg.so` reçoivent l'architecture `AD100`).
- **Expérimental sur Longshot** : ce paquet a été compilé et vérifié sur VM (ABI, `dlopen`/`dlclose` NVML, coexistence Vulkan Lavapipe avec RenoDX), mais l'exécution réelle avec le runtime NGX `310.x` et le pilote NVIDIA nécessite le test sur votre RTX 3090.

---

## Vérification et dépannage

### 1. Lancer le diagnostic
```bash
dlssg-open-check
# Ou en indiquant explicitement un dossier de jeu personnalisé :
dlssg-open-check /chemin/vers/votre/dossier/longshot
```

### 2. Lancer avec les journaux activés
```bash
dlssg-open-longshot --log --auto
```
Lignes attendues :
- `dlssg-open nvml: nvmlDeviceGetArchitecture caller: libnvidia-ngx.so -> spoofed`
- `dlssg-open layer: instance created (retarget sm 86)`
- `dlssg-open layer: device created (VK_NVX_binary_import present)`
- `dlssg-open layer: Cubin substitute: ... -> sm_86 twin ...`
- dans le log de Longshot : `vk: DLSS Frame Gen (NGX): available`

### 3. Problèmes courants
- **`libnvidia-ngx-dlssg.so` absent ou non-ASCII** : vérifiez le résultat de `dlssg-open-check`. Si votre chemin contient des accents/espaces spéciaux, copiez `libnvidia-ngx-dlss*.so.*` dans `~/.local/share/longshot/ngx/`.
- **Erreur liée au sandbox Longshot** : testez une fois avec `HOS_SANDBOX=0 dlssg-open-longshot --auto`.
- **Désactiver temporairement sans désinstaller** :
  ```bash
  DISABLE_DLSSG_OPEN=1 ./Longshot
  ```
- **Alternative rapide si DLSS FG refuse de démarrer** : dans Longshot, gardez **DLSS (Preset K)** et passez simplement **Frame generation by = `FSR 3.1 FG`** (intégré, fonctionne en 2× sur tout GPU), ou utilisez **`lsfg-vk` 2.1+** (LSFG 4.0 HDR10).

---

## Désinstallation

```bash
./uninstall.sh
```
Supprime la couche, le shim NVML, le manifeste et les raccourcis dans `~/.local/bin`, sans toucher aux réglages de Longshot ni de RenoDX.
