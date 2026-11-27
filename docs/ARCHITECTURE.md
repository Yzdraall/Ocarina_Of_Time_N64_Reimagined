# Architecture Technique — Zelda: Ocarina of Time Reimagined

## 1. Contraintes Non Négociables
1. **Zéro émulation / Zéro Reshade** : Exécution native C/C++ dans le vrai moteur `Shipwright 9.3.1` (`soh.exe`), avec extensions directes dans le backend graphique `libultraship` Fast3D Direct3D 11 (`GfxRenderingAPIDX11` / `GfxWindowBackendDXGI` + HLSL).
2. **Déterminisme 20 Hz (`R_UPDATE_RATE`)** : `Play_Main`, physique, gravité et compteurs de frames d'animation demeurent strictement à 20 Hz (`R_UPDATE_RATE == 3`). Les fréquences 60 / 120 / 240+ Hz proviennent exclusivement de l'interpolation matricielle et spatiale sous-frame (`M3`).
3. **Séparation stricte 3D / HUD** :
   - **Passe 3D (cible M4)** : Rendu scène vers cible HDR linéaire `DXGI_FORMAT_R16G16B16A16_FLOAT` (`RGBA16F`, MSAA 8x + Alpha-to-Coverage en `Profile_Ultra`) avec depth buffer `DXGI_FORMAT_D32_FLOAT` en **Reversed-Z** (`Near -> 1.0`, `Far -> 0.0`, `GREATER_EQUAL`).
   - **Passe Post-3D Pré-HUD (cible M4)** : Brouillard exponentiel continu, GTAO (`Profile_Ultra`, masqué sur `BgJpeg`, eau additive et particules), résolution MSAA et tonemapping AgX vers le buffer LDR.
   - **Passe 2D / HUD** : `Interface_Draw` et `KaleidoScope` sont rendus pixel-exact après la résolution/tonemapping 3D.
4. **Submodules propres** : `external/Shipwright` et `external/Shipwright/libultraship` demeurent sans commits locaux; toute modification upstream est exportée via `scripts/export_patches.ps1` dans `patches/*.patch` et réappliquée à la demande par `scripts/apply_patches.ps1`.

## 2. Profils Matériels Commutables à Chaud
| Paramètre | `Profile_Perf` (iGPU / 120+ FPS) | `Profile_Ultra` (GPU dédié) |
| :--- | :--- | :--- |
| Framebuffer 3D (M4) | `RGBA16F` + `D32_FLOAT` Reversed-Z | `RGBA16F` + `D32_FLOAT` Reversed-Z |
| Anti-Aliasing | Off | MSAA 8x + Alpha-to-Coverage |
| Filtrage textures | Anisotrope 4x + 3-points N64 | Anisotrope 16x + 3-points N64 |
| Point lights dynamiques | Jusqu'à 8 | Jusqu'à 32 |
| Ombres temps réel | Directionnelle 512x512 | Cascades 2048x2048 + PCF doux |
| GTAO | Désactivé | Activé (masqué sur UI/eau/BgJpeg) |
| Tonemapping | AgX pré-HUD | AgX pré-HUD |

## 3. Arborescence du Dépôt
- `external/Shipwright/` : Socle moteur `9.3.1` upstream pinné (sous-module Git propre).
- `patches/` : Patchs versionnés appliqués sur `Shipwright` (`01-shipwright.patch`) et `libultraship` (`02-libultraship.patch`).
- `src/` : Modules natifs (`core/HardwareProfiles.*`, `cli/ModTestArgs.*`, `testing/PerfMetrics.*`, `testing/PngCapture.*`, `testing/ModTestHarness.*`).
- `tests/` : Smoke tests et harnais déterministes (`test_m0_foundation.cpp`).
- `scripts/` : Scripts PowerShell portables (détection `vswhere`, audit sécurité `.zip`, extraction `runtime_assets/`, `vcpkg` partagé, build CMake+Ninja, gestion des patchs, garde-fou hygiène Git).
- `roms/` *(ignoré)* : ROM personnelle validée cryptographiquement (`oot_base.z64`).
- `runtime_assets/` *(ignoré)* : Archives `.o2r` (`oot.o2r`, `soh.o2r`) et `assets/` générées localement.

## 4. Baseline M1 (`x64\Release\soh.exe --mod-test=m1 --headless-bench --capture-dir=captures/m1`)
Mesures sur 300 frames par scène en `Profile_Perf` (1280×720, `Intel(R) Iris(R) Xe Graphics`, invariant `R_UPDATE_RATE == 3`) :

| Scène | `avg_ms` | `p99_ms` | `cpu_ms` | `gpu_ms` | Draws/f | RDP chg/f | GPU binds/f | `heap_delta` (B) | Capture PNG |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |
| `kokiri_forest` | 3.367 | 6.019 | 1.396 | 1.923 | 221.5 | 2070.7 | 380.0 | +651264 | PASS (1.78 MB) |
| `hyrule_field` | 4.054 | 7.198 | 2.020 | 1.983 | 159.9 | 1986.6 | 343.9 | +49152 | PASS (1.75 MB) |
| `market_day` | 3.851 | 7.410 | 1.748 | 2.054 | 193.4 | 2199.6 | 317.4 | -2138112 | PASS (1.77 MB) |
| `fire_temple` | 3.102 | 6.974 | 1.575 | 1.474 | 173.3 | 1417.7 | 270.1 | -16936960 | PASS (933 KB) |
| `water_temple` | 4.116 | 6.891 | 2.100 | 1.965 | 202.1 | 1682.9 | 389.6 | -221184 | PASS (684 KB) |
| `ganons_castle` | 2.956 | 5.346 | 1.591 | 1.317 | 136.3 | 915.2 | 220.3 | -217088 | PASS (993 KB) |

- **Test de fuite 20 salles consécutives** : `warmup = 752,652,288 B`, `end = 755,408,896 B`, `delta = +2,756,608 B` (`PASS`).
- **Point d'attention M2** : ~915 à 2200 changements d'état RDP et ~220 à 390 binds GPU par frame pour seulement ~136 à 222 draw calls — gros potentiel de réduction via déduplication d'état F3DEX2 et batching dans `Fast::Interpreter` & `GfxRenderingAPIDX11`.

