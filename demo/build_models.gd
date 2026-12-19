# Builds models.tscn: two real rigged glTF characters (Khronos sample models) on the checker floor.
#   godot --headless --path demo --script res://build_models.gd
extends SceneTree


func add(parent: Node, child: Node, root: Node) -> Node:
	parent.add_child(child)
	child.owner = root
	return child


func character(root: Node, path: String, name: String, pos: Vector3, scl: float, yaw: float, anim: String) -> void:
	var inst: Node3D = load(path).instantiate()
	inst.name = name
	inst.position = pos
	inst.scale = Vector3.ONE * scl
	inst.rotation_degrees = Vector3(0, yaw, 0)
	add(root, inst, root)
	root.set_editable_instance(inst, true)  # so the autoplay override below is saved
	var player: AnimationPlayer = inst.find_children("*", "AnimationPlayer", true, false)[0]
	player.autoplay = anim


func _init() -> void:
	var root := Node3D.new()
	root.name = "Models"

	var env := WorldEnvironment.new()
	env.name = "Env"
	env.environment = Environment.new()
	env.environment.background_mode = Environment.BG_COLOR
	env.environment.background_color = Color(0.12, 0.14, 0.22)
	env.environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.environment.ambient_light_color = Color(0.4, 0.4, 0.5)
	add(root, env, root)

	var sun := DirectionalLight3D.new()
	sun.name = "Sun"
	sun.rotation_degrees = Vector3(-45, -35, 0)
	add(root, sun, root)

	var cam := Camera3D.new()
	cam.name = "Camera"
	cam.position = Vector3(0, 1.6, 4.2)
	cam.rotation_degrees = Vector3(-14, 0, 0)
	cam.fov = 55
	cam.current = true
	add(root, cam, root)

	var floor := MeshInstance3D.new()
	floor.name = "Floor"
	var plane := PlaneMesh.new()
	plane.size = Vector2(8, 8)
	plane.subdivide_width = 3
	plane.subdivide_depth = 3
	floor.mesh = plane
	var m := StandardMaterial3D.new()
	m.albedo_texture = load("res://checker.png")
	floor.material_override = m
	add(root, floor, root)

	character(root, "res://models/Fox.glb", "Fox", Vector3(-0.9, 0, 0), 0.02, 60, "Walk")
	character(root, "res://models/CesiumMan.glb", "CesiumMan", Vector3(1.0, 0, 0.3), 1.2, -30, "Animation")

	# --- touch screen UI (laid out by Godot at 256 x 192) ---
	var ui := CanvasLayer.new()
	ui.name = "UI"
	add(root, ui, root)
	var bg := ColorRect.new()
	bg.name = "Bg"
	bg.color = Color(0.08, 0.09, 0.14)
	bg.set_anchors_preset(Control.PRESET_FULL_RECT)
	add(ui, bg, root)

	var header := Panel.new()
	header.name = "Header"
	header.set_anchors_preset(Control.PRESET_TOP_WIDE)
	header.offset_bottom = 26
	var hs := StyleBoxFlat.new()
	hs.bg_color = Color(0.85, 0.42, 0.15)
	hs.border_color = Color(1, 0.75, 0.4)
	hs.border_width_bottom = 2
	header.add_theme_stylebox_override("panel", hs)
	add(ui, header, root)
	var title := Label.new()
	title.name = "Title"
	title.text = "GDSi · Godot en DS/DSi"
	title.add_theme_font_size_override("font_size", 14)
	title.set_anchors_preset(Control.PRESET_FULL_RECT)
	title.offset_left = 8
	title.vertical_alignment = VERTICAL_ALIGNMENT_CENTER
	add(header, title, root)

	var hint := Label.new()
	hint.name = "Hint"
	hint.text = "¡Toca un botón para cambiar la animación del zorro!"
	hint.add_theme_font_size_override("font_size", 12)
	hint.add_theme_color_override("font_color", Color(0.8, 0.85, 1.0))
	hint.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	hint.position = Vector2(8, 32)
	hint.size = Vector2(240, 36)
	add(ui, hint, root)

	var row := HBoxContainer.new()
	row.name = "Buttons"
	row.position = Vector2(8, 76)
	row.size = Vector2(240, 34)
	row.add_theme_constant_override("separation", 6)
	add(ui, row, root)
	for anim in ["Walk", "Run", "Survey"]:
		var b := Button.new()
		b.name = "Btn" + anim
		b.text = anim
		b.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		b.add_theme_font_size_override("font_size", 13)
		add(row, b, root)

	var icon := TextureRect.new()
	icon.name = "Icon"
	icon.texture = load("res://models/Fox_0.png")
	icon.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	icon.stretch_mode = TextureRect.STRETCH_SCALE
	icon.position = Vector2(8, 120)
	icon.size = Vector2(64, 64)
	add(ui, icon, root)
	var info := Label.new()
	info.name = "Info"
	info.text = "Fox: 24 huesos\nCesiumMan: 19 huesos\nMúsica y sonido 3D"
	info.add_theme_font_size_override("font_size", 11)
	info.position = Vector2(80, 122)
	info.size = Vector2(170, 50)
	add(ui, info, root)
	var fps := Label.new()
	fps.name = "Fps"
	fps.text = "-- fps"
	fps.add_theme_font_size_override("font_size", 11)
	fps.add_theme_color_override("font_color", Color(0.5, 1.0, 0.6))
	fps.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT
	fps.set_anchors_preset(Control.PRESET_BOTTOM_RIGHT)
	fps.offset_left = -80
	fps.offset_top = -18
	fps.offset_right = -6
	fps.offset_bottom = -2
	add(ui, fps, root)

	# --- audio ---
	var music := AudioStreamPlayer.new()
	music.name = "Music"
	music.stream = load("res://sfx/music.wav")
	music.volume_db = -4
	music.autoplay = true
	add(root, music, root)
	var click := AudioStreamPlayer.new()
	click.name = "Click"
	click.stream = load("res://sfx/click.wav")
	add(root, click, root)
	var hum := AudioStreamPlayer3D.new()
	hum.name = "Hum"
	hum.stream = load("res://sfx/hum.wav")
	hum.autoplay = true
	hum.unit_size = 2.0
	hum.max_distance = 20.0
	hum.position = Vector3(-0.9, 0.5, 0)
	add(root, hum, root)

	var packed := PackedScene.new()
	packed.pack(root)
	ResourceSaver.save(packed, "res://models.tscn")
	print("saved res://models.tscn")
	quit(0)
