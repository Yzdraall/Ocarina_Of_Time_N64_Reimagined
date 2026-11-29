# Ocarina of Time — Refonte Technique, Performance & Pipeline Graphique Natif

Refonte moteur C/C++ et pipeline graphique natif Direct3D 11 / HLSL pour *The Legend of Zelda: Ocarina of Time* (N64), construite directement dans le vrai moteur `HarbourMasters/Shipwright` (`9.3.1` — `soh.exe`) et son backend `libultraship` Fast3D DX11/DXGI.

## Principes Architecturaux
- **Zéro émulation / Zéro Reshade** : Exécution native C/C++ (CMake + Ninja + MSVC x64) dans `soh.exe` avec backend graphique natif `libultraship` Direct3D 11 (`GfxRenderingAPIDX11` / `GfxWindowBackendDXGI`).
- **Déterminisme 20 Hz sacré** : La simulation (`Play_Main`, `R_UPDATE_RATE == 3`, physique, gravité, timers) reste strictement à 20 Hz ; les fréquences 60 / 120 / 240+ Hz reposent sur l'interpolation matricielle et spatiale.
- **Séparation stricte 3D / HUD** : Brouillard, éclairage per-pixel, GTAO et tonemapping AgX s'appliquent uniquement à la scène 3D avant la passe orthographique 2D (`Interface_Draw`, `KaleidoScope`).
- **Submodule propre & reproductible** : `external/Shipwright` reste strictement propre sur le tag `9.3.1` (`f0599f96f8d442f26d0fa1c5cedafddacd56633f`). Nos modifications upstream sont versionnées sous `patches/01-shipwright.patch` et `patches/02-libultraship.patch`.
- **Zéro asset sous copyright dans Git** : Aucune ROM ni archive `.o2r`/`.otr` n'est incluse ou trackée.

## Prérequis
- Windows 10/11 x64
- Visual Studio 2022 ou 2026 Build Tools (workload C++ avec `cl.exe`, CMake, Ninja)
- Windows SDK 10.0.26100.0+
- Git + connexion Internet au premier build (`vcpkg` / dépendances `Shipwright`)
- Une copie personnelle légale de *The Legend of Zelda: Ocarina of Time*

## Emplacement de la ROM & Extraction des Assets
Utilisez `scripts/safe_extract_rom_zip.ps1` (audit antivirus Microsoft Defender CLI + inspection ZIP en mémoire + magic bytes + validation SHA-1 avant écriture disque) ou déposez votre ROM N64 (`.z64`, `.n64`, `.v64`) dans `roms/` (ignoré par Git).

Tous les SHA-1 listés dans `external/Shipwright/soh/assets/yml/config.yml` sont synchronisés automatiquement par `scripts/extract_assets.ps1` et `scripts/safe_extract_rom_zip.ps1` (PAL, NTSC, GC, Master Quest, Debug).

## Commandes d'Extraction, Build & Tests

```powershell
# 1. Extraire les assets hors de Git (dans runtime_assets/)
powershell -ExecutionPolicy Bypass -File .\scripts\extract_assets.ps1

# 2. Compiler le moteur complet soh.exe + oot_m0_smoke_test (RelWithDebInfo + Release)
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Config Both

# 3. Vérifier le socle M0 (smoke test + vrai moteur soh.exe)
.\build\relwithdebinfo\oot_m0_smoke_test.exe
.\build\release\oot_m0_smoke_test.exe
.\build\relwithdebinfo\external\Shipwright\soh\soh.exe --mod-test=m0
.\x64\Release\soh.exe --mod-test=m0

# 4. Vérifier l'hygiène Git et exporter les patchs proprement
powershell -ExecutionPolicy Bypass -File .\scripts\export_patches.ps1 -ResetSubmodules
powershell -ExecutionPolicy Bypass -File .\scripts\verify_git_hygiene.ps1
```

### Tests & Benchmarks CLI (`--mod-test`)
- `.\build\release\oot_m0_smoke_test.exe` : Validation matérielle D3D11 (`RGBA16F`, `D32_FLOAT`, MSAA 8x), profils et parseur CLI.
- `.\x64\Release\soh.exe --mod-test=m0` : Validation démarrage réel du moteur + détection `oot.o2r` + bascule profils.
- `--mod-test=<m1|m2|m3|m4|m5|all> --headless-bench --capture-dir=captures/m1` : Suite de tests déterministes dans le vrai moteur `soh.exe`, métriques GPU/CPU et captures PNG.

## Profils Matériels
- **`Profile_Perf`** : Cible iGPU / ≥ 60 FPS stables, < 16,6 ms/frame (anisotrope 16x, MSAA 4x + Alpha-to-Coverage, ombres 1024, GTAO Off).
- **`Profile_Ultra`** : Cible GPU dédié (MSAA 8x + Alpha-to-Coverage, GTAO pré-HUD, ombres 2048x2048 PCF, anisotrope 16x).
