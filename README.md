# GDSi: escenas de Godot 4 en Nintendo DS / DSi

Un motor pequeño que convierte escenas de Godot 4 a un formato binario para la DS/DSi y las
reproduce con el hardware 3D de la consola. La idea es la misma que la de BR3DS (Godot →
volcado → empaquetador → runtime nativo), pero hecho desde cero para una generación más vieja.

![Godot (izquierda) y la DS en DeSmuME (derecha)](docs/godot_vs_ds.png)

## Cómo funciona

```
escena .tscn ──(tools/godot/export_scene.gd, Godot headless)──▶ JSON + PNG
JSON ──(tools/pack.py)──▶ nitrofs/scenes/*.gsc ──(source/gdsi, libnds)──▶ ROM .nds
```

| Pieza | Qué hace |
|---|---|
| `tools/godot/export_scene.gd` | Recorre la escena y vuelca nodos, mallas, materiales, texturas y animaciones. |
| `tools/pack.py` | Lo pasa a punto fijo 20.12, compila cada superficie a una *display list* GX empaquetada, simplifica mallas para no pasar el límite de polígonos, convierte texturas a formatos de la DS e integra la luz ambiente en la emisión. |
| `source/gdsi/` | Runtime en C: carga el `.gsc`, sube texturas a VRAM, reproduce animaciones (interpolación lineal, *nlerp* para rotaciones), calcula matrices en punto fijo y dibuja con `glCallList`. |
| `source/main.c` | Visor de ejemplo: escena arriba y estadísticas abajo. |

### Qué soporta de Godot

- `Node3D`, `MeshInstance3D` (mallas primitivas y `ArrayMesh`), `Camera3D`, `DirectionalLight3D`,
  `OmniLight3D` (aproximada como direccional), `WorldEnvironment` (color de fondo y luz ambiente), `AnimationPlayer`
  (con `autoplay`).
- `StandardMaterial3D`: color albedo, textura albedo, *unshaded*, transparencia, *cull mode*, emisión y color de vértice
  (este último solo en materiales *unshaded*).
- Pistas de animación de posición, rotación, escala y `visible`.

### Límites del hardware que el empaquetador tiene en cuenta

- **2048 polígonos y 6144 vértices por frame.** `--tri-budget` (1800 por defecto) simplifica las mallas con
  meshoptimizer si la escena se pasa.
- **Texturas:** se reducen a potencia de 2 (`--tex-max`, 128 por defecto) y se guardan con paleta de 256 colores,
  con el color 0 transparente para recortes, o en A3I5 para translucidez. Hay 256 KB de VRAM para texturas (bancos A y B).
- **4 luces direccionales por vértice**, sin sombras ni *shaders*.
- **Vértices en 4.12** (±8 unidades): las mallas grandes se normalizan y se reescalan en tiempo de ejecución.

## Compilar

Hace falta Docker (para BlocksDS), Python 3 con `pillow` (y `meshoptimizer`, opcional) y Godot 4.3.

```bash
pip install pillow meshoptimizer
```

```bash
godot --headless --path demo --script res://build_demo.gd
```

```bash
make scene GODOT=godot PROJECT=demo SCENE=main.tscn
```

```bash
make docker
```

El resultado es `gdsi.nds`. Se prueba en melonDS o DeSmuME, o en una DSi con TWiLight Menu++ (en modo DSi usa
133 MHz y 16 MB).

Para usar tu propia escena, apunta `PROJECT` a la carpeta de tu proyecto de Godot y `SCENE` a la escena dentro de él.

### Controles del visor

| | |
|---|---|
| Cruceta | Orbitar la cámara |
| L / R | Alejar / acercar |
| SELECT | Siguiente animación |
| START | Volver a la cámara de la escena |

## Siguientes pasos

- Audio (`AudioStreamPlayer` → IMA-ADPCM con maxmod).
- Mallas con esqueleto (*skinning* por CPU o animación por vértices horneada).
- Texto 2D y UI en la pantalla táctil (`Control`, `Label`) con el motor 2D.
- *Culling* por *frustum* y LOD para escenas más grandes.
- API de scripts para la lógica del juego (callbacks en C por nodo).
