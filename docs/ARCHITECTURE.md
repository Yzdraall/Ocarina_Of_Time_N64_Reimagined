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
