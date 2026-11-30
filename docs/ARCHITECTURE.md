# Architecture Technique — Zelda: Ocarina of Time Reimagined

## 1. Contraintes Non Négociables
1. **Zéro émulation / Zéro Reshade** : Exécution native C/C++ dans le vrai moteur `Shipwright 9.3.1` (`soh.exe`), avec extensions directes dans le backend graphique `libultraship` Fast3D Direct3D 11 (`GfxRenderingAPIDX11` / `GfxWindowBackendDXGI` + HLSL).
2. **Déterminisme 20 Hz (`R_UPDATE_RATE`)** : `Play_Main`, physique, gravité et compteurs de frames d'animation demeurent strictement à 20 Hz (`R_UPDATE_RATE == 3`). Les fréquences 60 / 120 / 240+ Hz proviennent exclusivement de l'interpolation matricielle et spatiale sous-frame (`M3`).
3. **Séparation stricte 3D / HUD** :
   - **Passe 3D (M4)** : Rendu scène vers cible HDR linéaire `DXGI_FORMAT_R16G16B16A16_FLOAT` (`RGBA16F`, MSAA 4x en `Profile_Perf` / 8x en `Profile_Ultra`, + Alpha-to-Coverage) avec depth buffer `DXGI_FORMAT_D32_FLOAT` en **Reversed-Z** (`Near -> 1.0`, `Far -> 0.0`, `GREATER_EQUAL`).
   - **Passe Post-3D Pré-HUD (M4)** : Brouillard exponentiel continu (dans la passe 3D), GTAO (Perf et Ultra, le plan lointain — ciel, `BgJpeg` — n'est jamais occulté), résolution MSAA et tonemapping AgX vers le buffer LDR.
   - **Passe 2D / HUD** : `Interface_Draw` et `KaleidoScope` sont rendus pixel-exact après la résolution/tonemapping 3D.
4. **Submodules propres** : `external/Shipwright` et `external/Shipwright/libultraship` demeurent sans commits locaux; toute modification upstream est exportée via `scripts/export_patches.ps1` dans `patches/*.patch` et réappliquée à la demande par `scripts/apply_patches.ps1`.

## 2. Profils Matériels Commutables à Chaud
| Paramètre | `Profile_Perf` (iGPU / ≥ 60 FPS stables) | `Profile_Ultra` (GPU dédié) |
| :--- | :--- | :--- |
| Framebuffer 3D (M4) | `RGBA16F` + `D32_FLOAT` Reversed-Z | `RGBA16F` + `D32_FLOAT` Reversed-Z |
| Anti-Aliasing | MSAA 4x + Alpha-to-Coverage | MSAA 8x + Alpha-to-Coverage |
| Filtrage textures | Anisotrope 16x + 3-points N64 | Anisotrope 16x + 3-points N64 |
| Point lights dynamiques | Jusqu'à 8 | Jusqu'à 32 |
| Ombres temps réel | Directionnelle 1024x1024 | Directionnelle 2048x2048 + PCF Poisson |
| GTAO (demi-résolution) | Activé (frame < 14 ms mesurée) | Activé (ciel / fonds au plan lointain exclus, HUD jamais touché) |
| Tonemapping | AgX + S-curve pré-HUD | AgX + S-curve pré-HUD |

## 3. Arborescence du Dépôt
- `external/Shipwright/` : Socle moteur `9.3.1` upstream pinné (sous-module Git propre).
- `patches/` : Patchs versionnés appliqués sur `Shipwright` (`01-shipwright.patch`) et `libultraship` (`02-libultraship.patch`).
- `src/` : Modules natifs (`core/HardwareProfiles.*`, `core/ModSettings.*`, `cli/ModTestArgs.*`, `anim/InterpolationMath.*`, `gpu/ShaderDiskCache.*`, `gpu/M4*.*` (rendu M4), `gpu/GpuTimers.*`, `testing/PerfMetrics.*`, `testing/PngCapture.*`, `testing/ModTestHarness.*`).
- `tests/` : Smoke tests et tests unitaires (`test_m0_foundation.cpp`, `test_m3_interpolation.cpp`).
- `tools/hd_asset_pipeline/` : Pipeline Python hors-ligne des matériaux HD (normal/ORM/émissif DDS + manifest), testé par `pytest`.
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

## 6. M3 — Interpolation Haute Fréquence & Widescreen Géométrique (`feat(m3)`)

### 6.1 Base de mesure : correctif du chronomètre `graph.c`
`RunFrame()` (`graph.c`) est une coroutine : chaque frame après la première reprend au label `nextFrame` via `goto`, ce qui saute l'initialisation des locales de la boucle, dont `uint64_t freq = GetFrequency()`. Le chronométrage ajouté en M1 divisait donc par une variable **non initialisée** (comportement indéfini). Dans les builds LTCG, l'emplacement de pile conservait par hasard la bonne valeur (les chiffres M1/M2 du §4/§5 sont cohérents entre eux); sans LTCG (`OOT_ENABLE_LTCG=OFF`, builds d'itération), les temps tombaient à ~6·10⁻⁵ ms. La fréquence est désormais lue à l'endroit où elle sert. Toutes les mesures M3 sont faites avec ce correctif, sur des binaires **sans LTCG** des deux côtés (iso-flags) :
- **Avant** (`build/bench/m3_audit`) : moteur `fix(m2)` + correctif du chronomètre + compteurs d'interpolation + harnais M3 (mêmes métriques que le binaire final);
- **M3** (`build/bench/m3`) : état commité.

### 6.2 Interpolation (`frame_interpolation.cpp`, `src/anim/InterpolationMath.*`)
- **Matrices rigides** : chaque `MtxF` interpolée est décomposée en translation + échelle + rotation; la rotation est interpolée en **SLERP quaternion au plus court arc**, l'échelle et la translation linéairement. Au-delà de 90° entre deux ticks, la rotation est prise telle quelle (`rotation_snaps`). Les matrices non affines ou d'échelle nulle (projections, billboards écrasés) gardent l'interpolation linéaire élément par élément.
- **Ops Euler** (`Matrix_RotateZYX`, `Matrix_TranslateRotateZYX`, `Matrix_SetTranslateRotateYXZ`) : l'ancien lerp d'angles `s16` tournait dans le mauvais sens quand la représentation d'Euler basculait entre deux ticks. Les deux ticks sont maintenant évalués par le code matriciel du jeu sur l'identité puis interpolés comme transformations rigides. Le harnais vérifie à chaque run, avec le code moteur, que rejouer l'op via `Matrix_Mult`/`Matrix_Put` égale son application directe (erreur max `2.4·10⁻⁷`).
- **Coupures** :
  - *Caméra* : par vue, saut de l'œil (> 150 u et > 4 × le pas précédent + 50), rotation du regard (> 70° et > 3 × la précédente + 20°), ou changement de clé structurelle (scène, salle, caméra active, état/caméra de cinématique). Le pas mémorisé après une coupure est plafonné au seuil : un mouvement rapide continu (Grappin, Epona, projectile à 200 u/tick) ne coupe qu'à son départ.
  - *Acteurs* : époque par acteur incrémentée à `Actor_Init` (réutilisation de slot) et sur saut de position selon la même règle.
  - *Tick coupé* : sur une coupure caméra, le tick entier est affiché sans interpolation. Sans cela, la géométrie placée relativement à l'œil (soleil, lune, lens flare, pluie) et les nœuds de lumière réutilisés d'une scène à l'autre restaient interpolés à travers le saut (5 matrices par test avant correctif).
- **Scroll UV** : Shipwright 9.3.1 interpole déjà `Gfx_TexScrollEx` (33 appels) et `Gfx_TwoTexScrollEx` (275 appels) de `x` vers `x + pas` sans repli (le modulo 2048 est appliqué avant), donc sans retour arrière; `Gfx_TexScroll`/`Gfx_TwoTexScroll` n'ont aucun appelant. Le seul scroll non interpolé, `Gfx_TwoTexScrollPrimColor` (config de dessin de scène `func_8009CF84`), passe désormais par `Gfx_TwoTexScrollEx`. Les 5 schémas d'appel réels, débordement du compteur `u32` compris, sont couverts par `tests/test_m3_interpolation.cpp` (26 vérifications).
- **Dernière sous-frame = tick simulé** : SoH rejoue la display list brute à `t = 1`. `scripts/m3_audit.ps1` lance un process par fréquence (`--interp-fps=20/60/120/240`, même historique de simulation depuis le boot) et compare les captures : **18/18 identiques au pixel** à 60/120/240 Hz.

### 6.3 Widescreen
- **Hor+ et culling** : `WidescreenActorCulling` activé par défaut (`src/core/ModSettings.*`). Dans la bande latérale hors 4:3 et dans la profondeur vanilla, un acteur est dessiné **et mis à jour** (exclusions de glitchs de SoH conservées). Au-delà de la profondeur vanilla (`DisableDrawDistance = 2`), seuls les acteurs de décor (catégories BG, PROP, DOOR, CHEST) sont dessinés, sans mise à jour. `DisableLOD` suit `forceHighLodModels` du profil.
- **Salles pré-rendues (`BgJpeg`, forme de salle 1)** : pillarbox 4:3 sans étirement. `Play_Draw` force le ratio du viewport de jeu (`aspectbridge`), `Fast3dGui` le centre; projection, culling et HUD suivent le même ratio. Parmi les 6 scènes de référence, aucune n'est pré-rendue dans Shipwright (le Marché est de forme 0) : le harnais charge des salles candidates et teste la première réellement pré-rendue (Ruelle, scène 30).
- **HUD** : SoH ancre déjà les éléments du HUD aux bords réels de l'écran (`OTRGetRectDimensionFromLeftEdge`/`RightEdge`), sans étirement. C'est vérifié par les captures `edge_1280x720.png` / `edge_1680x720.png`, pas réimplémenté.

### 6.4 Résultats Avant vs M3 (`benchmarks/m3_interpolated.json`)
| Test | Avant | M3 |
| :--- | :--- | :--- |
| Téléportation +1500 u (120 Hz, 10 ticks) | 5 matrices interpolées à travers le saut, 83 matrices « papier » (déformation d'échelle max **74 %**), 0 coupure acteur → FAIL | **0** saut, 0 papier (déformation max 3.5·10⁻⁷), 1 coupure acteur, 2 coupures caméra → PASS |
| Changement de scène (120 Hz, 10 ticks) | 5 sauts, 98 papier (74 %) → FAIL | **0** saut, 0 papier → PASS |
| Acteurs de la bande Hor+ dessinés, 16:9 | 20 / 80 → FAIL | **180 / 180** → PASS |
| Idem 21:9 | 20 / 180 → FAIL | **340 / 340** → PASS |
| Salle pré-rendue (Ruelle) | étirée (ratio image 1.597) → FAIL | **4:3 (1.333)**, centrée → PASS |
| Matrices « papier » en jeu (6 scènes, 60/120/240 Hz) | 3 494 / 6 700 / 13 366 (déformation d'échelle max 74 %, `water_temple`) | **0 / 0 / 0** |
| Coupures caméra parasites en jeu (6 scènes × 3 fréquences) | 0 | **0** |
| NaN/Inf, sous-frames/tick = fps/20, captures déterministes, fuite 20 salles, `R_UPDATE_RATE == 3` | PASS | PASS |

#### Gate de performance 20 Hz (`bench_ab.ps1 -GateBaseline fixm2_timer`, 6 tours entrelacés, médianes par scène)
| Scène | Avant `avg_ms` | M3 `avg_ms` | Avant `p99_ms` | M3 `p99_ms` | Draws/f (Avant → M3) |
| :--- | ---: | ---: | ---: | ---: | :--- |
| `kokiri_forest` | 3.552 | 3.701 | 6.976 | 7.831 | 221.6 → 242.6 |
| `hyrule_field` | 3.321 | 3.007 | 6.723 | 6.243 | 160.1 → 179.0 |
| `market_day` | 3.869 | 3.721 | 7.946 | 6.686 | 193.3 → 207.2 |
| `fire_temple` | 3.646 | 2.536 | 8.247 | 4.977 | 164.9 → 164.9 |
| `water_temple` | 4.290 | 3.581 | 8.943 | 6.112 | 201.8 → 209.8 |
| `ganons_castle` | 3.080 | 2.195 | 5.898 | 5.264 | 136.4 → 136.4 |
| **Moyenne** | **3.626** | **3.124** | **7.456** | **6.186** | — |

Gate **PASS** (0 crash / 6, `cpu` 1.194 vs 1.511, `gpu` 1.854 vs 2.006 ms). L'écart favorable à M3 n'est **pas** un gain attribuable : les tours 1 et 3 sont à égalité (3.00 vs 2.98, 3.86 vs 3.82 ms) et l'avance se concentre sur les tours où M3 passe en premier (dérive thermique). À 20 Hz, M3 dessine 0 à +10 % de draws (bande Hor+ et distance étendue) sans régression mesurable.

### 6.5 Coût par fréquence (M3, run unique non entrelacé, indicatif)
| Hz | Sous-frames/tick | `avg_tick_ms` (moy. 6 scènes) | ms par frame présentée | `p99_tick_ms` (moy.) | Draws/tick (moy.) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 20 | 1 | 2.368 | 2.368 | 4.524 | 190.0 |
| 60 | 3 | 7.625 | 2.542 | 14.841 | 565.0 |
| 120 | 6 | 16.140 | 2.690 | 34.437 | 1130.0 |
| 240 | 12 | 25.665 | 2.139 | 52.876 | 2259.9 |

Le coût d'un tick croît avec le nombre de sous-frames; une frame présentée coûte 2.1 à 2.7 ms en moyenne (1.3 à 3.3 ms selon la scène). Pour tenir en temps réel, un tick doit être rendu en moins de 50 ms (20 Hz de simulation) : c'est le cas en moyenne et au p99 jusqu'à 120 Hz; à 240 Hz la moyenne (25.7 ms) tient mais le p99 moyen (52.9 ms) dépasse le budget, donc des frames sont manquées en pointe sur cet iGPU (i5-1335U).

## 7. M4 — Remake Moderne du Rendu (`feat(m4.1)` → `feat(m4)`)

Tout le rendu M4 vit dans `src/gpu/` (C++) et dans le template HLSL `default.shader.hlsl` du backend Fast3D D3D11 (exporté dans `patches/02-libultraship.patch`). La DA est commutable avec Vanilla (`OOT_M4=rz=0,hdr=0,...` = rendu d'origine). Le template shader est lu depuis `runtime_assets/soh.o2r`, que `build_release.ps1` recopie après chaque build.

### 7.1 Chaîne de rendu d'une frame
1. **Ombres** (`M4Shadows`) : les casters OPA de la frame N sont rendus au début de la frame N+1 dans une shadow map D32 (1024 Perf / 2048 Ultra), ortho calée au texel autour du focus (E = 1100 extérieur / 650 intérieur). Le blob d'ombre vanilla est masqué (`EmissiveClass::BlobShadow`).
2. **Scène 3D** vers `RGBA16F` MSAA (4x / 8x + A2C) + `D32_FLOAT` Reversed-Z. Éclairage par pixel : 9 floats ajoutés par sommet (`M4POS`, `M4NRM`, `M4SET`, `M4FOG`) aux seuls programmes éclairés, light sets RSP en `Buffer<float4>` (t8), hémisphère ciel/sol, point lights (8 / 32), brouillard exponentiel `(exp(k·f) − 1)/(exp(k) − 1)`.
3. **Matériaux PBR** (`M4Materials`) : manifest `hd_overrides` (chemins relatifs, `dds/`), normal / ORM / émissif (t10–t12), albédo HD seulement en upscale entier exact, GGX, AO matériau sur l'indirect. Les DDS sont mis en cache par chemin (les textures sont réuploadées à chaque salle).
4. **Eau** (M4.4) : textures « water » des scènes : rides animées sur la normale, Fresnel vers la couleur d'horizon / brouillard, reflets GGX du soleil, opacité rasante. Caustiques sur les surfaces sous le plan d'eau mesuré à la frame précédente (y moyen + bornes xz des triangles d'eau horizontaux).
5. **Fonds pré-rendus & skybox** (M4.4) : draws `BgJpeg` SINGLE/MULTI (marqués par l'interpréteur autour de `Gfxs2dexBgCopy` / `Bg1cyc`) et panoramas `vr_*`/skybox échantillonnés en bicubique Catmull-Rom ; override HD optionnel `hd_overrides/bgjpeg/<chemin>.dds` (upscale entier, vrai ratio) ; rectangles placés au plan lointain (Z forward 1 / Reversed-Z 0) pour ne jamais masquer les acteurs.
6. **GTAO** (M4.4, `M4PostFx`) : passe 1 = profondeur linéaire demi-résolution (R32F, lecture MSAA échantillon 0), passe 2 = AO horizon (3 directions × 3 pas × 2 côtés, rayon monde 40, force 0,8) en R8 ; flou 4×4 bilinéaire appliqué dans le composite. Projection transmise par l'interpréteur (`M4SetProjection`). Le ciel (plan lointain) n'est jamais occulté.
7. **Post pré-HUD** : bloom, tonemap AgX + S-curve (épaule AgX), CAS, `Sanitize` (Inf/NaN → 0).
8. **HUD** : `Interface_Draw` / `KaleidoScope` après le composite, jamais touchés par une passe 3D (marqueur `0x4B`).

### 7.2 Résultats du méga-gate (`run_m4_gate.ps1`, moyennes des 6 scènes de référence, ms GPU)
| Passe | Vanilla | `Profile_Perf` | `Profile_Ultra` |
| :--- | ---: | ---: | ---: |
| Ombres | 0,00 | 0,04 | 0,19 |
| Scène 3D (eau incluse) | 1,28 | 3,00 | 5,79 |
| GTAO | — | 1,22 | 2,56 |
| Post (bloom, tonemap, CAS, resolve) | — | 0,95 | 1,98 |
| HUD | 0,10 | 0,15 | 0,24 |
| **Frame moyenne** (pire scène) | 2,38 (3,15) | 5,49 (6,22) | 9,02 (9,98) |
| **Frame p99** moyenne (pire scène) | 4,47 (11,09) | 7,86 (10,72) | 12,13 (15,20) |

Budget 16,6 ms tenu partout ; l'auto-arbitrage (cap des point lights → GTAO off en Perf → MSAA 2x) n'a pas été déclenché. Le GTAO est activé en Perf car la frame reste < 14 ms. Couverture PBR : 2 393 entrées de manifest, 3 370 textures appariées, 3 360 albédos HD, 0 échec de chargement, 92,2 % des draws 3D.

### 7.3 Test de fuite
Le tas du processus (`HeapWalk`) est stable à ±0,01 Mo sur le cycle établi. Les variations résiduelles des private bytes (jusqu'à +25 Mo) venaient des pools internes du pilote D3D : chaque échantillon est donc pris après GPU idle + `ClearState` + `IDXGIDevice3::Trim` (`M4TrimDriverMemory`). Résultat : régime établi ≤ 1,9 Mo et total ≤ 3,8 Mo sur les 9 runs (seuils 4 / 24 Mo). Le harnais affiche la répartition tas / reste à chaque run.

### 7.4 Gate
`run_m4_gate.ps1` enchaîne m4 (Vanilla / Perf / Ultra), m1, m2 et m3 ; m3 tourne en un processus par fréquence (`--interp-fps=20/60/120/240`) pour respecter le timeout de 180 s par lancement (240 Hz ≈ 165 s).

## 8. Notes de Build
- **LTCG** : Shipwright active `/GL` + `/LTCG` sur `soh` en Release. `OOT_ENABLE_LTCG=OFF` par défaut pour l'itération; les binaires de benchmark comparés à la référence M1 sont construits avec `-DOOT_ENABLE_LTCG=ON`. Les éditions de liens sont sérialisées (pool Ninja `link_pool=1`) et `LINK=/CGTHREADS:1` limite la RAM du code-gen LTCG.
- **Dépendances d'en-têtes Ninja** : Ninja reconnaît le préfixe `/showIncludes` de `cl.exe` octet par octet. Avec un MSVC localisé (français), CMake écrit ce préfixe dans la page de code de la console de configuration, `cl.exe` l'émet dans celle de la console de build : si elles diffèrent, plus aucune dépendance d'en-tête n'est suivie. `toolchain_env.ps1` fixe `VSLANG=1033` (effectif avec le pack de langue anglais); sinon, configurer et compiler depuis la même console.
- **Isolation des réglages entre runs** : le moteur sauvegarde `runtime_assets/shipofharkinian.json` à la sortie. `bench_ab.ps1` et `m3_audit.ps1` le restaurent avant chaque run, pour que les réglages par défaut d'un binaire (M3 active le culling Hor+, la distance étendue et les modèles HD) ne fuient pas dans le run d'un autre; `bench_ab.ps1 -ConfigCVars 'gEnhancements.X=0,...'` force des réglages identiques pour tous les candidats.
- **Export des patchs** : `export_patches.ps1` fait écrire le diff par Git (`--output`) pour préserver les octets non-ASCII des sources Shipwright.
