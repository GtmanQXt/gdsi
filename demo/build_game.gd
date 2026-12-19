# Builds game.tscn: a small original game driven by GDScript (scripts/), to show GDSi's script runner.
#   godot --headless --path demo --script res://build_game.gd
extends SceneTree


func add(parent: Node, child: Node, root: Node) -> Node:
	parent.add_child(child)
	child.owner = root
	return child


func label(root: Node, parent: Node, name: String, text: String, pos: Vector2, size: Vector2, fs: int,
		color := Color.WHITE) -> Label:
	var l := Label.new()
	l.name = name
	l.text = text
	l.position = pos
	l.size = size
	l.add_theme_font_size_override("font_size", fs)
	l.add_theme_color_override("font_color", color)
	add(parent, l, root)
	return l


func _init() -> void:
	var root := Node3D.new()
	root.name = "Juego"
	root.set_script(load("res://scripts/juego.gd"))

	var env := WorldEnvironment.new()
	env.name = "Env"
	env.environment = Environment.new()
	env.environment.background_mode = Environment.BG_COLOR
	env.environment.background_color = Color(0.1, 0.12, 0.2)
	env.environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.environment.ambient_light_color = Color(0.45, 0.45, 0.55)
	add(root, env, root)

	var sun := DirectionalLight3D.new()
	sun.name = "Sol"
	sun.rotation_degrees = Vector3(-55, -30, 0)
	add(root, sun, root)

	var cam := Camera3D.new()
	cam.name = "Camara"
	cam.position = Vector3(0, 5.2, 5.6)
	cam.rotation_degrees = Vector3(-42, 0, 0)
	cam.fov = 60
	cam.current = true
	add(root, cam, root)

	var floor := MeshInstance3D.new()
	floor.name = "Suelo"
	var plane := PlaneMesh.new()
	plane.size = Vector2(8, 8)
	plane.subdivide_width = 3
	plane.subdivide_depth = 3
	floor.mesh = plane
	var fm := StandardMaterial3D.new()
	fm.albedo_texture = load("res://checker.png")
	floor.material_override = fm
	add(root, floor, root)

	var player := Node3D.new()
	player.name = "Jugador"
	player.set_script(load("res://scripts/jugador.gd"))
	add(root, player, root)
	var man: Node3D = load("res://models/CesiumMan.glb").instantiate()
	man.name = "CesiumMan"
	man.scale = Vector3.ONE * 1.1
	add(player, man, root)

	# coins: a flat cylinder standing up, spun by its script
	var coins := Node3D.new()
	coins.name = "Monedas"
	add(root, coins, root)
	var cyl := CylinderMesh.new()
	cyl.top_radius = 0.22
	cyl.bottom_radius = 0.22
	cyl.height = 0.06
	cyl.radial_segments = 12
	cyl.rings = 0
	var gold := StandardMaterial3D.new()
	gold.albedo_color = Color(1.0, 0.78, 0.15)
	gold.emission_enabled = true
	gold.emission = Color(0.35, 0.22, 0.0)
	for i in 6:
		var c := Node3D.new()
		c.name = "Moneda%d" % i
		c.set_script(load("res://scripts/moneda.gd"))
		c.position = Vector3(i - 2.5, 0.45, -1)
		add(coins, c, root)
		var mi := MeshInstance3D.new()
		mi.name = "Malla"
		mi.mesh = cyl
		mi.material_override = gold
		mi.rotation_degrees = Vector3(90, 0, 0)
		add(c, mi, root)
	coins.get_child(0).set("giro", 5.0)   # one coin spins faster: a value set in the inspector

	# --- touch screen UI ---
	var ui := CanvasLayer.new()
	ui.name = "UI"
	add(root, ui, root)
	var bg := ColorRect.new()
	bg.name = "Fondo"
	bg.color = Color(0.08, 0.09, 0.14)
	bg.set_anchors_preset(Control.PRESET_FULL_RECT)
	add(ui, bg, root)
	var header := Panel.new()
	header.name = "Cabecera"
	header.set_anchors_preset(Control.PRESET_TOP_WIDE)
	header.offset_bottom = 26
	var hs := StyleBoxFlat.new()
	hs.bg_color = Color(0.2, 0.55, 0.3)
	hs.border_color = Color(0.5, 0.9, 0.55)
	hs.border_width_bottom = 2
	header.add_theme_stylebox_override("panel", hs)
	add(ui, header, root)
	label(root, header, "Titulo", "Recoge monedas · GDScript en DS", Vector2(8, 4), Vector2(240, 20), 13)
	label(root, ui, "Marcador", "Monedas: 0", Vector2(10, 36), Vector2(160, 28), 18, Color(1, 0.85, 0.3))
	var clock := label(root, ui, "Reloj", "30", Vector2(176, 30), Vector2(70, 40), 30, Color(0.8, 0.9, 1))
	clock.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT
	var msg := label(root, ui, "Mensaje", "Cruceta: moverse", Vector2(10, 78), Vector2(236, 40), 12,
		Color(0.8, 0.85, 1.0))
	msg.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	var btn := Button.new()
	btn.name = "Reiniciar"
	btn.text = "Reiniciar"
	btn.position = Vector2(60, 130)
	btn.size = Vector2(136, 40)
	btn.add_theme_font_size_override("font_size", 15)
	add(ui, btn, root)
	# a connection made "in the editor": saved in the scene, exported to the DS
	btn.pressed.connect(root._on_reiniciar_pressed, CONNECT_PERSIST)

	var fps := label(root, ui, "Fps", "-- fps", Vector2(176, 174), Vector2(74, 16), 11, Color(0.5, 1.0, 0.6))
	fps.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT   # the viewer writes the frame rate here

	var coin_snd := AudioStreamPlayer.new()
	coin_snd.name = "Moneda"
	coin_snd.stream = load("res://sfx/click.wav")
	add(root, coin_snd, root)
	var music := AudioStreamPlayer.new()
	music.name = "Musica"
	music.stream = load("res://sfx/music.wav")
	music.volume_db = -6
	music.autoplay = true
	add(root, music, root)

	var packed := PackedScene.new()
	packed.pack(root)
	ResourceSaver.save(packed, "res://game.tscn")
	print("saved res://game.tscn")
	quit()
