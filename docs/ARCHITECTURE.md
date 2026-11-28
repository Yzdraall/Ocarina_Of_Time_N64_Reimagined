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
- `src/` : Modules natifs (`core/HardwareProfiles.*`, `cli/ModTestArgs.*`, `gpu/ShaderDiskCache.*`, `testing/PerfMetrics.*`, `testing/PngCapture.*`, `testing/ModTestHarness.*`).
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
- **Point d'attention M2** : ~915 à 2200 changements d'état RDP et ~220 à 390 binds GPU par frame pour ~136 à 222 draw calls. La bisection M2 (§5) a montré que réduire ces compteurs ne réduit **pas** le temps de frame sur cette machine : à ~2.4 ms/frame le coût est dominé par la simulation et le driver, pas par le nombre d'appels d'état.

## 5. M2 — Bisection, Correctif & État Retenu (`fix(m2)`)

### 5.1 Méthodologie de mesure
- **A/B entrelacé** (`scripts/bench_ab.ps1`) : chaque binaire exécute le même chemin `--mod-test=m1 --headless-bench` (mêmes 6 scènes, 25 frames de warmup, 300 frames mesurées), l'ordre est inversé à chaque tour (ABAB → BABA) et on compare la **moyenne sur les scènes des médianes par scène**. Sur l'i5-1335U, la dérive thermique fait varier l'absolu de 2.4 à 4.2 ms/frame entre deux séries : un run isolé n'a aucune valeur.
- **Bruit mesuré** : ~4 % run à run sur `avg_ms` / `p99_ms`; la répartition `cpu_sim` / `gpu_submit` se déplace avec le point d'attente du driver (tolérance 10 %).
- **Gate de performance** : `bench_ab.ps1 -GateBaseline m1` échoue (exit 1) si un candidat crashe une seule fois, ou dépasse M1 de plus de 5 % en `avg_ms` / `p99_ms` ou de plus de 10 % en `cpu_ms` / `gpu_ms`.
- **Captures déterministes** : `Rand_Seed` est ré-ensemencé à la fin de `Play_Init` (`OotModTest_OnPlayInit`) et la capture est prise à la **frame de gameplay 150 relative à la scène** (`gameplayFrames` est cumulatif). Deux exécutions donnent des PNG identiques au pixel près (6/6, `max_delta = 0`, `scripts/compare_captures.ps1`).

### 5.2 Bisection des optimisations M2 initiales
L'ancienne mesure M2 (×8 sur `avg_ms`, p99 > 100 ms) provenait d'un run unique pollué; elle n'est pas reproductible. Bisection entrelacée (7 configurations × 5 tours, tours stables 4–5, moyenne des 6 scènes) :

| Configuration (base = M2 corrigé) | Tour 4 `avg_ms` | Tour 5 `avg_ms` | Effet mesuré | Décision |
| :--- | ---: | ---: | :--- | :--- |
| M1 (référence) | 2.40 | 2.35 | — | — |
| M2 complet (dédup corrigée) | 2.45 | 2.39 | dans le bruit | — |
| `DISCARD` au lieu du ring `NO_OVERWRITE` | 2.22 | 2.37 | dans le bruit | ring **retiré** |
| sans déduplication RDP | 2.41 | 2.40 | dans le bruit (draws −13 % sans gain de temps) | dédup **retirée** |
| sans préchargement async | 2.34 | 2.44 | dans le bruit; **0/5 crash** contre **8/25** avec (dont `0xC0000374` heap corruption) | préchargement **retiré** |
| `MAX_TRI_BUFFER` 256 au lieu de 1024 | 2.46 | 2.35 | dans le bruit, draws inchangés | revenu à **256** |
| collisions vanilla au lieu de la grille | 2.54 | 2.39 | OC 2.0–2.4 µs vs 2.0–2.2 µs, **AT 0.48 µs vs 1.1–1.35 µs** (grille plus lente) | grille **retirée** |

Également retirés : SIMD AVX2 (bit-exact mais aucun gain mesurable, et `/arch:AVX2` exclut des CPU), caches `Sampler/DepthStencil/Rasterizer` (le runtime D3D11 déduplique déjà les objets d'état identiques), et quatre bugs de la déduplication RDP (slots de texture non invalidés, `mBoundFbId`) disparus avec elle.

### 5.3 État retenu
- **Cache shaders disque v2 (`ShaderDiskCache`)** : `shader_cache/d3d11_cc_v2.bin`, clé `{shader_id0, shader_id1, FNV-1a de la source HLSL, options}` (une modification du générateur HLSL invalide l'entrée), écriture différée de 2 s sans nouvelle compilation (1 écriture par run à froid), aucun thread de pré-compilation. Run à froid : 54 compilations `D3DCompile` synchrones; à chaud : 0 (54 hits). Gain : ~0.4 s de démarrage cumulé (≈ 7.6 ms par shader, soit une frame à 120 Hz évitée à chaque première rencontre d'un shader), invisible dans la fenêtre mesurée car ces compilations tombent pendant le warmup.
- **Pause `KaleidoScope` en 1 frame** : rendu temps réel sur la scène vivante (`openFrames = 1`, capture valide).
- **Gate `--mod-test=m2`** : captures valides et à la frame déterministe, contrat du cache shader (à chaud ⇒ 0 compilation, à froid ⇒ ≥ 1 écriture disque), pause 1 frame, fuite 20 salles, `R_UPDATE_RATE == 3`. La non-régression de performance est vérifiée hors processus par `bench_ab.ps1 -GateBaseline m1`.

### 5.4 A/B entrelacé M1 vs `fix(m2)` (6 tours, médianes par scène)
| Scène | M1 `avg_ms` | fix(m2) `avg_ms` | M1 `p99_ms` | fix(m2) `p99_ms` | Draws/f (M1 → fix) |
| :--- | ---: | ---: | ---: | ---: | :--- |
| `kokiri_forest` | 3.062 | 3.211 | 7.333 | 7.219 | 221.5 → 221.6 |
| `hyrule_field` | 2.271 | 2.248 | 4.721 | 4.719 | 160.1 → 160.1 |
| `market_day` | 2.444 | 2.550 | 5.198 | 5.483 | 193.6 → 193.3 |
| `fire_temple` | 2.069 | 1.951 | 4.711 | 3.997 | 167.3 → 164.9 |
| `water_temple` | 2.556 | 2.490 | 4.930 | 5.283 | 202.5 → 201.8 |
| `ganons_castle` | 1.721 | 1.720 | 4.565 | 4.283 | 136.3 → 136.4 |
| **Moyenne** | **2.354** | **2.362** | **5.243** | **5.164** | — |

Gate formel (série distincte, machine chaude) : `avg 4.187 vs 4.278`, `p99 9.027 vs 9.390`, `cpu 1.693 vs 1.710`, `gpu 2.420 vs 2.512` ms → **PASS**, **0 crash / 6** (0 crash sur les 31 exécutions de `fix(m2)` de cette validation : m0, m1, m2 froid/chaud, 3 séries A/B, cache froid/chaud). Une première série gatée avait échoué sur `p99` (+16 %, porté par `kokiri_forest`); une série à trois voies avec un binaire témoin `m1det` (moteur M1 + harnais actuel) a ramené les trois binaires à ±1.5 % : l'écart était de la dérive, pas une régression.

- **Test de fuite 20 salles** : `delta = +2,084,864 B` (froid) / `-14,569,472 B` (chaud) → `PASS`.
- **Invariant 20 Hz (`R_UPDATE_RATE == 3`)** : `PASS`.

## 6. Notes de Build
- **LTCG** : Shipwright active `/GL` + `/LTCG` sur `soh` en Release. `OOT_ENABLE_LTCG=OFF` par défaut pour l'itération; les binaires de benchmark comparés à la référence M1 sont construits avec `-DOOT_ENABLE_LTCG=ON`. Les éditions de liens sont sérialisées (pool Ninja `link_pool=1`) et `LINK=/CGTHREADS:1` limite la RAM du code-gen LTCG.
- **Dépendances d'en-têtes Ninja** : Ninja reconnaît le préfixe `/showIncludes` de `cl.exe` octet par octet. Avec un MSVC localisé (français), CMake écrit ce préfixe dans la page de code de la console de configuration, `cl.exe` l'émet dans celle de la console de build : si elles diffèrent, plus aucune dépendance d'en-tête n'est suivie. `toolchain_env.ps1` fixe `VSLANG=1033` (effectif avec le pack de langue anglais); sinon, configurer et compiler depuis la même console.
- **Export des patchs** : `export_patches.ps1` fait écrire le diff par Git (`--output`) pour préserver les octets non-ASCII des sources Shipwright.
