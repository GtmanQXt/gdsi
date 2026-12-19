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
| `tools/gdsc.py` y `source/gdsi/gds_*.c` | Compilador de GDScript a *bytecode* y máquina virtual que lo ejecuta en la DS. |
| `source/main.c` | Visor de ejemplo: escena arriba y estadísticas abajo. |

### Qué soporta de Godot

- `Node3D`, `MeshInstance3D` (mallas primitivas y `ArrayMesh`), `Camera3D`, `DirectionalLight3D`,
  `OmniLight3D` (aproximada como direccional), `WorldEnvironment` (color de fondo y luz ambiente), `AnimationPlayer`
  (con `autoplay`).
- `StandardMaterial3D`: color albedo, textura albedo, *unshaded*, transparencia, *cull mode*, emisión y color de vértice
  (este último solo en materiales *unshaded*).
- Pistas de animación de posición, rotación, escala y `visible`, también sobre huesos (`Skeleton3D:hueso`).
- `Skeleton3D` + mallas con *skin* (ver abajo).
- `AudioStreamPlayer` y `AudioStreamPlayer3D` (WAV, OGG o MP3, con bucle) y UI con `Control`, `Label`, `Button`,
  `ColorRect`, `TextureRect`, `Panel` y contenedores (ver «UI y audio»).
- Scripts en un subconjunto de GDScript (ver «Scripts en GDScript»).

### Mallas con esqueleto

![Godot (izquierda) y cuatro momentos en la DS](docs/skinning.png)

La DS no tiene *skinning* por hardware. GDSi usa el mismo método que los juegos comerciales de la consola:

- El empaquetador asigna cada vértice al hueso con más peso (*skinning* rígido) y ordena los triángulos por hueso.
- En la *display list* mete un comando `MTX_RESTORE` cada vez que cambia el hueso.
- Cada frame, el runtime calcula la matriz de cada hueso (`bind inverso × pose × esqueleto × cámara`) y la guarda en la
  pila de matrices del hardware (posiciones 1 a 29).
- La CPU no deforma ningún vértice: el coste por frame es una matriz por hueso, no un cálculo por vértice.

Límites: como mucho 29 huesos por malla (si hay más, los menos usados se fusionan con su padre) y sin mezcla de pesos,
así que se notan quiebres en las uniones. Para suavizarlas conviene añadir más huesos o más segmentos a la malla.

### Prueba con modelos reales

![Godot (izquierda) y tres momentos en la DS](docs/models.png)

`demo/models.tscn` (generada con `demo/build_models.gd`) pone dos modelos de muestra de glTF de Khronos sobre el suelo:

| Modelo | Huesos | Triángulos originales | En la DS |
|---|---|---|---|
| Fox (animación `Walk`) | 24 | 576 | 576 |
| CesiumMan | 19 | 4672 | 1192 |

La escena corre a 60 fps en DeSmuME (modo DS, 67 MHz) con 1800 triángulos por frame.

```bash
make scene GODOT=godot SCENE=models.tscn
```

Cosas que salieron al probarla:

- **Bucle de las animaciones:** las animaciones de glTF se importan sin bucle, igual que en Godot. Hay que activar
  *Loop Mode* en las opciones de importación del modelo (ya está hecho en `demo/models/*.import`) y luego regenerar la
  escena que lo instancia, porque una instancia con *editable children* guarda su propia copia de las animaciones.
- **Presupuesto de triángulos:** se reparte de forma que las mallas pequeñas se quedan enteras y se recortan las grandes.
  La simplificación se hace sobre posiciones soldadas, porque las costuras de UV impedían que meshoptimizer bajara de
  unos 1700 triángulos en CesiumMan.
- **Mallas sin normales:** el zorro de glTF no trae normales. Godot las sustituye por (0, 0, 1) en todos los vértices,
  así que pinta la malla entera de un color que depende de su orientación, y el empaquetador hace lo mismo. Con
  `--generate-normals` (en `tools/pack.py`) se calculan normales suavizadas.

Créditos de los modelos: [Fox](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/Fox)
(modelo CC0 de PixelMannen, *rigging* y animación CC-BY 4.0 de @tomkranis) y
[CesiumMan](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/CesiumMan) (CC-BY 4.0, Cesium).
Licencias en `demo/models/*.LICENSE.md`.

### Color

![Godot, la DS antes y la DS ahora](docs/color.png)

Godot calcula la luz en espacio lineal, aplica el *tonemapping* y convierte a sRGB. La DS multiplica colores sRGB y su
luz por vértice es una recta en N·L (`emisión + difuso × N·L`), así que no puede reproducir la curva tal cual. El
empaquetador, para cada material:

- convierte a lineal el albedo, la luz ambiente, la emisión y la luz principal, como hace Godot;
- calcula la curva de Godot `sRGB(tonemap(albedo × (ambiente + sol × N·L) + emisión))`, con los *tonemappers*
  Linear, Reinhard, Filmic y ACES;
- usa como emisión de la DS el valor exacto del lado sin luz (N·L ≤ 0), y como difuso la pendiente que mejor sigue la
  parte iluminada;
- redondea hacia arriba al pasar a 5 bits, porque la DS trunca en sus cálculos de luz.

La luz principal se envía a la DS en blanco, porque su color ya va dentro de cada material, y las demás se envían en
proporción a ella. Una textura multiplica igual a los dos lados, así que el mismo ajuste vale para materiales con textura.

Medido en `demo/colortest.tscn` (esferas fijas de varios colores) contra Godot: el error medio por zonas baja de 11.4
a 8.9 sobre 255, y en el lado sin luz y el punto más iluminado de cada esfera, de 11.0 a 6.2. Lo que queda está en los
tonos medios: la curva de Godot es cóncava y la DS solo puede trazar una recta. Además, la DS no tiene brillo
especular por defecto, así que los reflejos de Godot no aparecen.

### UI y audio

![La UI en Godot y en la pantalla táctil de la DS](docs/ui.png)

**UI en la pantalla táctil.** Los nodos `Control` de la escena van a la pantalla de abajo:

- El exportador mete la escena en un `SubViewport` de 256×192 y deja que Godot calcule el *layout* (anclajes,
  contenedores, tamaños automáticos), así que se diseña la UI en Godot a ese tamaño.
- La fuente de cada `Label` y `Button` se vuelca tal cual (por defecto, la Open Sans de Godot) y el empaquetador la
  rasteriza en 4 bits de alfa para cada tamaño que se usa, con los caracteres 32–255 (español incluido).
- Se usan los colores y *StyleBoxFlat* del tema (fondo, borde, esquinas redondeadas, estilo `pressed` de los botones),
  `modulate`, alineación, ajuste de línea y `line_spacing`. Las imágenes de `TextureRect` se escalan según su
  `stretch_mode`.
- La DS dibuja la UI con la CPU en un mapa de bits de 16 bits y solo la redibuja cuando cambia algo (un toque, un
  texto nuevo, un nodo que se muestra u oculta). Un redibujado completo cuesta menos de un frame.
- Los botones responden al toque y cuentan al soltar dentro, como en Godot.

**Audio.** Cada sonido pasa por ffmpeg a mono y se codifica en IMA-ADPCM, que la DS decodifica por hardware
(4 bits por muestra, unos 43 dB de relación señal/ruido). Hasta 22 050 Hz por defecto (`--audio-rate`).

- Los puntos de bucle salen del recurso de Godot (`loop_mode` y `loop_begin/end` de WAV, o `loop` y `loop_offset` de
  OGG/MP3) y se ajustan a múltiplos de 8 muestras.
- `volume_db`, `pitch_scale` y `autoplay` se respetan.
- `AudioStreamPlayer3D` usa el modelo de distancia inversa de Godot (`unit_size`, `max_distance`) y un paneo según
  el lado de la cámara en el que está, recalculado cada frame.

Comprobado en DeSmuME grabando su salida de audio: la música repite su bucle cada 8 s, el zumbido 3D del zorro suena
1.5 veces más por la izquierda (el zorro está a la izquierda de la cámara) y el clic suena al tocar un botón.

**Streaming de música.** Los sonidos de 64 KB de ADPCM o más (`--stream-min`, en KB; `-1` para no hacerlo nunca)
no entran en la escena: el empaquetador los escribe en su propio archivo de NitroFS junto a ella
(`demo.gsc.s0`, `.s1`...) y la DS los lee poco a poco mientras suenan. Solo ocupan 34 KB de RAM, sea cual sea su
duración: una canción de 3 minutos a 22 050 Hz son unos 2 MB, la mitad de la RAM de una DS.

- El ADPCM por hardware no sirve para un búfer circular: al repetir, el canal vuelve al estado guardado al principio
  del bucle en vez de seguir. Así que el ARM9 decodifica el ADPCM por software (con los mismos pasos y límites que el
  hardware, desde la ITCM) a un búfer PCM de 16 bits de 16 384 muestras que un canal repite sin fin.
- Para saber por dónde va el canal, los temporizadores 2 y 3 del ARM9 cuentan muestras con el mismo reloj que el
  sonido: el canal avanza una muestra cada `T = 16 756 991 / freq` ciclos a BUS/2, y el temporizador 2, a BUS con
  recarga `2T`, desborda una vez por muestra. No se desfasan nunca.
- Cada `gdsi_update()` decodifica hasta medio búfer por delante de la posición contada. Así el canal puede ir hasta
  0,37 s por delante o por detrás de la cuenta y seguir sonando bien (el mezclador de DeSmuME, por ejemplo, lee la
  memoria del sonido más de 46 ms tarde). Si un frame tarda más que eso, se cuenta en `s->streamUnderruns`.
- El archivo guarda el estado del decodificador en el punto de bucle, así que el bucle es exacto a la muestra.
- Una música a la vez; los `AudioStreamPlayer3D` en *streaming* también ajustan volumen y paneo.

Comprobado en DeSmuME con ruido blanco como música (para que la correlación no se confunda entre compases iguales):
en 24 s y tres vueltas del bucle, cada ventana de 0,25 s grabada coincide con la muestra esperada, sin saltos ni
cortes. La única deriva es la de 22 048,7 Hz (la frecuencia real del canal) frente a 22 050 Hz. Un sonido sin bucle
se para solo al acabar y cierra su archivo. La demo sigue a 57-60 fps.

**API para la lógica del juego** (`source/gdsi/gdsi.h`):

```c
gdsi_ui_init();                               // una vez, si s->hasUi
gdsi_ui_update(s);                            // cada frame, después de scanKeys()
int b = gdsi_ui_clicked(s);                   // el Button soltado este frame, o -1
if (b == gdsi_find_node(s, "BtnRun")) gdsi_play(s, "Run");
gdsi_ui_set_text(s, gdsi_find_node(s, "Score"), "Puntos: 10");
gdsi_sound_play(s, gdsi_find_node(s, "Click"));
```

El visor de ejemplo (`source/main.c`) sigue dos convenciones: un `Button` cuyo texto es el nombre de una animación
la reproduce (y hace sonar el `AudioStreamPlayer` llamado `Click`), y un `Label` llamado `Fps` muestra los fps.

Los sonidos de la demo (`demo/sfx`) se generan con `tools/make_demo_sounds.py`, que escribe los bucles en el WAV para
que Godot los lea.

### Scripts en GDScript

Los nodos pueden llevar scripts escritos en un **subconjunto de GDScript**. El exportador los saca de la escena,
`tools/gdsc.py` los compila a *bytecode* y la ROM los ejecuta con una máquina virtual pequeña en C
(`source/gdsi/gds_vm.c`), con los nombres enlazados a los nodos del motor (`source/gdsi/gds_bind.c`).
Así se puede escribir la lógica del juego sin tocar C.

![Juego de ejemplo con scripts en DeSmuME](docs/game.png)

La demo (`demo/game.tscn`, generada con `demo/build_game.gd`) es un juego original: recoger monedas en 30 segundos.
Sus scripts están en `demo/scripts/`:

```gdscript
extends Node3D

@export var velocidad := 5.0
@onready var anim = $Modelo/AnimationPlayer

func _process(delta):
    var dir = Input.get_vector("ui_left", "ui_right", "ui_up", "ui_down")
    position += Vector3(dir.x, 0, dir.y) * velocidad * delta
    if dir.length() > 0:
        rotation.y = atan2(dir.x, dir.y)
        if not anim.is_playing():
            anim.play("Animation")
    else:
        anim.stop()
```

**Qué funciona.**

- `var`, `const`, `enum` y `signal`, con `@export` (se respetan los valores puestos en el inspector) y `@onready`.
- Tipos: `int`, `float`, `bool`, `String`, `Vector2`, `Vector3`, `Array` y nodos, con anotaciones de tipo.
- Funciones con argumentos por defecto.
- Control de flujo: `if`/`elif`/`else`, `while`, `for` (sobre `range`, arrays, cadenas y enteros) y `match` con
  patrones literales y `_`.
- Operadores: ternario, `in`/`not in`, `**`, operadores de bits y `%` para dar formato (`"%02d" % n`).
- `_ready` y `_process(delta)` en el mismo orden que Godot (`_ready` primero en los hijos).
- `$Ruta/A/Nodo`, `get_node`, `get_parent`, `get_children`, `queue_free` y `emit_signal`.
- Señales: las conexiones hechas en el editor y las hechas con `connect`.
  - `pressed` de los `Button`.
  - `animation_finished` de los `AnimationPlayer`.
- Propiedades `position`, `rotation`, `rotation_degrees`, `scale`, `visible`, `text` y `name`.
- Métodos `rotate_x/y/z`, `translate`, `show`, `hide`, `play`, `stop` e `is_playing`.
- `Input`: `is_action_pressed`, `is_action_just_pressed`, `is_action_just_released`, `get_axis` y `get_vector`.
- Funciones globales habituales: `print`, `str`, `abs`, `clamp`, `lerp`, `sin`, `cos`, `atan2`, `sqrt`, `randi`,
  `randf_range`, `deg_to_rad`, `min`, `max` y similares.
- Métodos de `Array`, `String` y vectores (`append`, `size`, `find`, `normalized`, `dot`, `distance_to`...).

**Qué no funciona (todavía).** El compilador da un error claro en español si encuentra:

- `await`/`yield`, diccionarios, lambdas, clases internas, `static`, `super` e `is`.
- `preload`/`load`, *setters*/*getters* y nodos `%Únicos`.
- Patrones `var` y `when` en `match`.

**Precisión.** Los `float` son de punto fijo 20.12: unos 3 decimales y un rango de ±524288. Los `int` son de 32 bits.

**Errores en tiempo de ejecución.** Se muestran en rojo en la pantalla de abajo como `script.gd:línea: error en
función(): mensaje`. Solo se cancela esa llamada y el juego sigue.

**Rendimiento.** Los scripts de la demo (8 nodos) tardan unos 1,5–1,7 ms por fotograma en una DS (67 MHz). El juego
va a unos 58 fps.

**Mandos.** Las acciones del *Input Map* del proyecto se traducen a los botones de la DS:

| Godot | DS |
|---|---|
| Flechas, WASD, cruceta y stick izquierdo del mando | Cruceta |
| Espacio, Z, J, botón 1 del mando | A |
| X, K, Retroceso, botón 0 | B |
| C, L, botón 3 | X |
| V, I, botón 2 | Y |
| Q, botón 9 / E, botón 10 | L / R |
| Intro, botón 6 | START |
| Esc, Tab, Mayús, botón 4 | SELECT |
| Botón izquierdo del ratón | Toque en la pantalla |

Las acciones de serie (`ui_accept`, `ui_cancel`, `ui_left`...) ya vienen asignadas.

Cuando la escena tiene scripts, el visor no usa los botones (ni la cámara orbital ni el cambio de animación).

Para comprobar un script sin compilar la ROM:

```bash
python3 tools/gdsc.py --check demo/scripts/*.gd
```

Las pruebas de la máquina virtual se ejecutan en el PC, con gcc:

```bash
python3 tests/gds/run_tests.py
```

### Límites del hardware que el empaquetador tiene en cuenta

- **2048 polígonos y 6144 vértices por frame.** `--tri-budget` (1800 por defecto) simplifica las mallas con
  meshoptimizer si la escena se pasa (primero las más grandes).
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
godot --headless --path demo --script res://build_game.gd
```

```bash
make scene GODOT=godot PROJECT=demo SCENE=game.tscn
```

(`build_demo.gd` y `SCENE=main.tscn` generan la escena de antes, sin scripts.)

```bash
make docker
```

El resultado es `gdsi.nds`. Se prueba en melonDS o DeSmuME, o en una DSi con TWiLight Menu++ (en modo DSi usa
133 MHz y 16 MB).

### Tu propio juego, en un paso

```bash
./gdsi.sh
```

Abre una ventana para elegir la escena (`.tscn`) de tu proyecto de Godot y hace el resto: busca `project.godot`,
revisa los scripts, exporta, empaqueta y compila la ROM, que queda como `<nombre de la escena>.nds` en esta carpeta.
Si no hay entorno gráfico (o falta `zenity`/`kdialog`), pregunta la carpeta y deja elegir la escena por número.
También se le puede pasar la escena: `./gdsi.sh ~/mi_juego/niveles/nivel1.tscn`.

Busca Godot como `godot`, `godot4` o el Flatpak `org.godotengine.Godot`; si está en otro sitio, usa
`GODOT=ruta/a/godot ./gdsi.sh`.

A mano es lo mismo con `make scene PROJECT=<carpeta del proyecto> SCENE=<escena dentro de él>` y `make docker`.

### Controles del visor

| | |
|---|---|
| Cruceta | Orbitar la cámara |
| L / R | Alejar / acercar |
| SELECT | Siguiente animación |
| START | Volver a la cámara de la escena |

## Siguientes pasos

- Brillo especular (la DS tiene una tabla de brillo por material) para acercar los reflejos de Godot.
- Mezcla de pesos en las uniones (vértices intermedios por CPU solo donde hace falta).
- UI también en la pantalla de arriba (sobre el 3D) y más nodos de UI (`ProgressBar`, `LineEdit`...).
- *Culling* por *frustum* y LOD para escenas más grandes.
- Más GDScript: `await`, diccionarios, lambdas y señales de más nodos (`Area3D`, `Timer`...).
