#!/usr/bin/env python3
"""Runs GDScript test cases through tools/gdsc.py and the VM built for the host (tests/gds/host.c).

    python3 tests/gds/run_tests.py [path/to/host-binary]
"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import gdsc

KEYS = {"ui_accept": 1, "ui_cancel": 2, "ui_right": 16, "ui_left": 32, "ui_up": 64, "ui_down": 128, "jump": 1}

# (name, {node: script source}, tree "name parent kind" lines, frames, events, expected output)
CASES = []


def case(name, scripts, tree, frames, expected, events="", values=None, conns=()):
    CASES.append((name, scripts, tree, frames, events, expected, values or {}, conns))


case("aritmética y tipos", {"Main": """
extends Node
func _ready():
	print(7 / 2, " ", 7 % 3, " ", -7 / 2, " ", 2 ** 10)
	print(7.0 / 2, " ", 1.5 * 4, " ", 0.1 + 0.2, " ", 10 - 2.5)
	print(1 == 1.0, " ", 3 > 2.5, " ", "a" < "b", " ", not 0)
	var x: float = 3
	var n: int = 3.9
	print(x, " ", n, " ", int(-2.7), " ", float(2))
	print(5 & 3, " ", 5 | 3, " ", 5 ^ 3, " ", 1 << 4, " ", ~0)
	print("si" if 3 > 2 else "no", " ", 3 in [1, 2, 3], " ", "ol" in "hola", " ", 4 not in [1])
"""}, ["Main -1 node"], 0, """3 1 -3 1024
3.5 6 0.3 7.5
true true true true
3 3 -2 2
1 7 6 16 -1
si true true true
errors 0""")

case("cadenas y formato", {"Main": """
func _ready():
	var s = "Vidas: %d" % 3
	print(s, " | ", "%s y %s" % ["a", 1.5], " | ", "%03d" % 7, " | ", "%.2f" % 3.14159, " | ", "%5d|" % 42)
	print(str(1, "-", 2.5, "-", Vector3(1, 2.5, -3)), " ", len("ñandú"), " ", "Hola".to_upper())
	print([1, "a", [2]], " ", str(null), " ", "%-4s|" % "ab", " ", "%+d" % 5)
"""}, ["Main -1 node"], 0, """Vidas: 3 | a y 1.5 | 007 | 3.14 |    42|
1-2.5-(1, 2.5, -3) 5 HOLA
[1, "a", [2]] <null> ab  | +5
errors 0""")

case("control de flujo", {"Main": """
enum Estado { QUIETO, CORRE = 5, SALTA }
const LIMITE = 3
func _ready():
	var t = 0
	for i in range(5):
		if i == 1:
			continue
		if i == 4:
			break
		t += i
	for i in range(10, 0, -3):
		t += i
	for c in "abc":
		t += 1
	for k in 3:
		t += 100
	var w = 0
	while true:
		w += 1
		if w >= LIMITE:
			break
	print(t, " ", w)
	for e in [Estado.QUIETO, Estado.CORRE, Estado.SALTA, 9]:
		match e:
			Estado.QUIETO:
				print("quieto")
			Estado.CORRE, Estado.SALTA:
				print("mueve ", e)
			_:
				print("otro")
"""}, ["Main -1 node"], 0, """330 3
quieto
mueve 5
mueve 6
otro
errors 0""")

case("funciones y arrays", {"Main": """
var items := []
func suma(a, b := 10, c: float = 0.5):
	return a + b + c
func fib(n):
	return n if n < 2 else fib(n - 1) + fib(n - 2)
func _ready():
	print(suma(1), " ", suma(1, 2), " ", suma(1, 2, 3), " ", fib(15))
	items.append(3)
	items.push_front(1)
	items.insert(1, 2)
	items += [4, 5]
	items[0] += 10
	print(items, " ", items.size(), " ", items.has(4), " ", items.find(5), " ", items[-1])
	items.erase(2)
	items.remove_at(0)
	print(items.pop_back(), " ", items.pop_front(), " ", items, " ", items.is_empty())
	var m = [[1, 2], [3, 4]]
	m[1][0] = 9
	print(m, " ", len(m))
	var copia = items.duplicate()
	copia.append(7)
	print(items, copia)
"""}, ["Main -1 node"], 0, """11.5 3.5 6 610
[11, 2, 3, 4, 5] 5 true 4 5
5 3 [4] false
[[1, 2], [9, 4]] 2
[4][4, 7]
errors 0""")

case("vectores y nodos", {"Player": """
extends Node3D
@export var speed := 2.0
@onready var malla = $Mesh
var t := 0.0
func _ready():
	position = Vector3(1, 0, 0)
	position.y += 0.5
	malla.position.z = -2
	$"../Info".text = "listo"
	var v = Vector3(3, 4, 0)
	print(v.length(), " ", v.normalized(), " ", v * 2, " ", v + Vector3.UP, " ", v.dot(Vector3(1, 1, 1)))
	print(Vector3(1, 0, 0).cross(Vector3(0, 1, 0)), " ", Vector2(1, 2) * 0.5, " ", v.x, " ", -v)
	print(get_parent().name, " ", get_node("Mesh").name, " ", has_node("Nada"), " ", speed, " ", get_parent().get_children())
func _process(delta):
	t += delta
	position.x += speed * delta
	rotate_y(delta)
"""}, ["Root -1 node", "Player 0 node3d", "Mesh 1 node3d", "Info 0 label"], 60, """[Info.text = listo]
5 (0.6, 0.8, 0) (6, 8, 0) (3, 5, 0) 7
(0, 0, 1) (0.5, 1) 3 (-3, -4, 0)
Root Mesh false 5 [Player, Info]
Player pos (5.980, 0.500, 0.000) rot_y 0.996 visible 1
Mesh pos (0.000, 0.000, -2.000) rot_y 0.000 visible 1
Info pos (0.000, 0.000, 0.000) rot_y 0.000 visible 1
errors 0""", values={"Player": {"speed": 5.0}})

case("señales", {"Main": """
signal golpe(cantidad)
var vidas = 3
func _ready():
	golpe.connect(_on_golpe)
	golpe.emit(1)
	emit_signal("golpe", 2)
	$Boton.pressed.connect(_on_boton)
	print("vidas ", vidas)
func _on_golpe(c):
	vidas -= c
func _on_boton():
	print("pulsado")
	$Anim.play("Corre")
func _on_anim_terminada(nombre = ""):
	print("terminó ", nombre)
"""}, ["Main -1 node", "Boton 0 button", "Anim 0 anim"], 3, """vidas 0
pulsado
[Anim.play(Corre)]
terminó 
Boton pos (0.000, 0.000, 0.000) rot_y 0.000 visible 1
Anim pos (0.000, 0.000, 0.000) rot_y 0.000 visible 1
errors 0""", events="1 emit Boton pressed\n2 emit Anim animation_finished\n",
     conns=[("Anim", "animation_finished", "Main", "_on_anim_terminada")])

case("entrada", {"Main": """
extends Node3D
var saltos = 0
func _process(delta):
	position.x += Input.get_axis("ui_left", "ui_right")
	if Input.is_action_just_pressed("jump"):
		saltos += 1
	if Input.is_action_pressed("ui_accept") and saltos == 2:
		print("dos saltos")
		set_process(false)
"""}, ["Main -1 node3d"], 6, """dos saltos
Main pos (1.000, 0.000, 0.000) rot_y 0.000 visible 1
errors 0""", events="0 10 0 0\n1 10 0 0\n2 20 0 0\n3 1 1 0\n4 1 0 0\n5 1 1 0\n")

case("varios scripts", {"Main": """
func _ready():
	$Enemigo.dañar(2)
	print("vida enemigo ", $Enemigo.vida)
	$Enemigo.vida = 10
	$Enemigo.muere.connect(_on_muere)
	$Enemigo.dañar(20)
func _on_muere(quien):
	print("murió ", quien.name)
	quien.queue_free()
""", "Enemigo": """
signal muere(quien)
var vida := 5
func _ready():
	print("enemigo listo")
func dañar(n):
	vida -= n
	if vida <= 0:
		muere.emit(self)
func _process(delta):
	print("no debe salir tras liberarse")
"""}, ["Main -1 node", "Enemigo 0 node3d"], 2, """enemigo listo
vida enemigo 3
murió Enemigo
[free Enemigo]
Enemigo pos (0.000, 0.000, 0.000) rot_y 0.000 visible 0
errors 0""")

case("errores en tiempo de ejecución", {"Main": """
var a = []
func _ready():
	print("antes")
	var x = a[3]
	print("no llega")
func _process(delta):
	var s = "puntos: " + 5
"""}, ["Main -1 node"], 1, """antes
ERROR: Main.gd:5: error en _ready(): índice 3 fuera del array (tamaño 0)
ERROR: Main.gd:8: error en _process(): no se puede sumar String y int: usa str() o el formato %
errors 2""")

case("matemáticas", {"Main": """
func _ready():
	print(sin(PI / 2), " ", cos(0), " ", snap(sin(1.0)), " ", sqrt(2.0), " ", abs(-3), " ", abs(-2.5))
	print(min(3, 1, 2), " ", max(1.5, 2), " ", clamp(15, 0, 10), " ", lerp(0.0, 10.0, 0.25), " ", sign(-4))
	print(floor(2.7), " ", ceil(2.1), " ", round(-2.5), " ", deg_to_rad(180), " ", rad_to_deg(PI))
	print(move_toward(0.0, 10.0, 3.0), " ", posmod(-1, 5), " ", fmod(7.5, 2.0), " ", atan2(1.0, 1.0))
	var r = randi_range(1, 6)
	print(r >= 1 and r <= 6, " ", randf() < 1.0)
func snap(x):
	return round(x * 1000) / 1000
"""}, ["Main -1 node"], 0, """1 1 0.842 1.414 3 2.5
1 2 10 2.5 -1
2 3 -3 3.142 180
3 4 1.5 0.785
true true
errors 0""")


def compile_case(scripts, tree, values, conns):
    names = [line.split()[0] for line in tree]
    srcs = [(n + ".gd", src) for n, src in scripts.items()]
    insts = [(names.index(n), i, values.get(n, {})) for i, n in enumerate(scripts)]
    cs = [(names.index(a), sig, names.index(b), m) for a, sig, b, m in conns]
    return gdsc.build_module(srcs, insts, cs, KEYS)


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else None
    tmp = tempfile.mkdtemp()
    if not host:
        host = os.path.join(tmp, "host")
        subprocess.run(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-I", os.path.join(ROOT, "source/gdsi"),
                        os.path.join(ROOT, "tests/gds/host.c"), os.path.join(ROOT, "source/gdsi/gds_vm.c"), "-lm",
                        "-o", host], check=True)
    failed = 0
    for name, scripts, tree, frames, events, expected, values, conns in CASES:
        try:
            mod = compile_case(scripts, tree, values, conns)
        except gdsc.CompileError as e:
            print("FALLO %s: no compila: %s" % (name, e))
            failed += 1
            continue
        mp, tp, ep = (os.path.join(tmp, x) for x in ("m.bin", "tree.txt", "ev.txt"))
        open(mp, "wb").write(mod)
        open(tp, "w").write("\n".join(tree) + "\n")
        open(ep, "w").write(events)
        r = subprocess.run([host, mp, tp, str(frames), ep], capture_output=True, text=True)
        out = r.stdout.strip()
        if out != expected.strip() or r.returncode or r.stderr.strip():
            failed += 1
            print("FALLO %s\n--- esperado\n%s\n--- obtenido\n%s\n%s" % (name, expected.strip(), out, r.stderr[-2000:]))
        else:
            print("ok   %s" % name)
    print("%d de %d casos bien" % (len(CASES) - failed, len(CASES)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
