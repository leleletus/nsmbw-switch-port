# Publicación en tiendas de Switch 2 (`hpak` y `BrewStore`)

Esta carpeta guarda los metadatos para las tiendas de **Nintendo Switch 2 (kaiHEN)**:

- `store/package.json`: archivo que **debe subirse en cada release de GitHub** (el sync diario de `hpak` lo lee del último release).
- `store/hpak/nsmbwnx.json`: ficha del paquete para `ouncebrew/hpak-repo`.
- `store/brewstore/nsmbwnx/manifest.json`: ficha del paquete para `HerXayah/brewstore-repo`.

## Reglas obligatorias en cada release

1. **NO confundir Switch 2 con Switch 1:**
   - Este repo publica dos binarios distintos en cada release:
     - **`NSMBWnx-Switch2.nro`** → **Switch 2 (kaiHEN)** — es el ÚNICO que usan `hpak` y `BrewStore`.
     - **`NSMBWnx-Switch1.nro`** → **Switch 1** — NO apuntar `source`/`file`/`asset` de `hpak` ni `BrewStore` a este archivo, ni subir el binario de Switch 1 con el nombre de Switch 2.
   - El nombre del asset de Switch 2 debe permanecer fijo como **`NSMBWnx-Switch2.nro`**.

2. **Crear el release siempre como borrador (`--draft`) primero:**
   - Sube primero **`NSMBWnx-Switch2.nro`**, **`NSMBWnx-Switch1.nro`** y **`package.json`** (actualizado).
   - Solo cuando **todos** estén subidos y verificados, publica el release (`gh release edit vX.Y.Z --draft=false --latest`).
   - Así `hpak` nunca lee un release público sin `package.json`.

3. **Campos de `store/package.json` (y `store/hpak/nsmbwnx.json`):**
   - Actualizar `version` (sin la `v`, ej. `"1.0.8"`), `changelog` y `updated` (en `nsmbwnx.json`, formato `DD/MM/YYYY HH:MM`).
   - Mantener siempre:
     ```json
     "dependencies": {},
     "requiredDeletion": [],
     "userDeletion": [
       "sdmc:/switch/NSMBWnx/"
     ]
     ```
   - `userDeletion` debe listar `sdmc:/switch/NSMBWnx/` porque contiene los datos del juego y las partidas (`hpak` pregunta antes de borrarlo). `requiredDeletion` queda vacío (`[]`).

## Ejemplo rápido de subida

```bash
# 1. Crear release en borrador con ambos .nro (Switch 2 y Switch 1) y package.json
gh release create vX.Y.Z NSMBWnx-Switch2.nro NSMBWnx-Switch1.nro setup_app/store/package.json --draft --title "vX.Y.Z"

# 2. Publicar como latest solo cuando todos los archivos estén arriba
gh release edit vX.Y.Z --draft=false --latest
```
