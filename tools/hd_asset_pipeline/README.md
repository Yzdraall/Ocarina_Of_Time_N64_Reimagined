# HD & PBR Offline Asset Pipeline (`tools/hd_asset_pipeline`)

Pipeline Python autonome générant les overrides matériels PBR/HD (`_albedo.dds`, `_nrm.dds`, `_rgh.dds`, `_emi.dds`) et `manifest.json` dans `runtime_assets/hd_overrides/` à partir de `runtime_assets/oot.o2r` (et d'éventuels packs `.o2r` déposés dans `runtime_assets/mods/`), exploitable directement par le chargeur D3D11 de `soh.exe`.

## Prérequis
Python 3.10+ avec les dépendances listées dans `requirements.txt` (`numpy`, `pillow`, `opencv-python`, `pytest`).  
Optionnel :
- `texconv.exe` (DirectXTex) dans le `PATH`, `TEXCONV_PATH`, ou passé via `--texconv` pour compresser les textures en `DXGI_FORMAT_BC7_UNORM_SRGB` / `DXGI_FORMAT_BC7_UNORM`. Sans `texconv.exe`, le pipeline produit des fichiers **DDS DX10** valides au format `DXGI_FORMAT_R8G8B8A8_UNORM_SRGB` / `DXGI_FORMAT_R8G8B8A8_UNORM` avec chaîne de mipmaps complète.
- Un modèle super-résolution `.onnx` optionnel via `--upscaler onnx --onnx-model <chemin>` (`onnxruntime`).

## Utilisation
Exécution depuis la racine du dépôt (`PYTHONPATH=tools` ou depuis `tools/`):

```powershell
# Simulation sans écriture disque (audit filtrage HUD/TLUT + estimation taille)
$env:PYTHONPATH = "tools"
python -m hd_asset_pipeline --preset scenes6 --dry-run

# Génération des 6 scènes de référence + Ruelle (--workers 1 par défaut, --scale auto = x2 en RGBA8 < 300 Mo, x4 en BC7)
python -m hd_asset_pipeline --preset scenes6 --verify

# Vérification seule d'un pack déjà généré
python -m hd_asset_pipeline --verify

# Génération complète du jeu avec encodeur BC7 externe si disponible
python -m hd_asset_pipeline --preset all --scale 4 --workers 2 --encoder bc7 --texconv C:\Tools\texconv.exe --verify
```

## Contrat de sortie (`runtime_assets/hd_overrides/manifest.json`)
- `schema_version`: `1`
- `generator`: `"hd_asset_pipeline"`
- `normal_convention`: `"directx_y_down"` (canal G inversé, vecteurs unitaires sur chaque mipmap)
- `entries["<normalized_o2r_resource_path>"]`:
  - `category`: `"stone" | "wood" | "grass" | "metal" | "water" | "emissive" | "character" | "bgjpeg" | "generic"`
  - `albedo`: DDS `DXGI_FORMAT_BC7_UNORM_SRGB` ou `DXGI_FORMAT_R8G8B8A8_UNORM_SRGB`
  - `normal`: DDS `DXGI_FORMAT_BC7_UNORM` ou `DXGI_FORMAT_R8G8B8A8_UNORM`
  - `roughness`: DDS ORM (`R = Roughness`, `G = Metallic`, `B = Cavity/AO`)
  - `emissive` *(optionnel)* : présent uniquement pour la classe `emissive` lorsque du glow est détecté

## Tests unitaires
```powershell
pytest tools/hd_asset_pipeline/tests
```
