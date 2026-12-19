# Builds colortest.tscn: static spheres in several albedos (and one textured) under one sun, to compare
# Godot's colours with the DS output. No animation, so both renders show the same frame.
#   godot --headless --path demo --script res://build_colortest.gd
extends SceneTree


func add(parent: Node, child: Node, root: Node) -> Node:
	parent.add_child(child)
	child.owner = root
	return child


func _init() -> void:
	var root := Node3D.new()
	root.name = "ColorTest"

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
	sun.rotation_degrees = Vector3(-40, -50, 0)
	add(root, sun, root)

	var cam := Camera3D.new()
	cam.name = "Camera"
	cam.position = Vector3(0, 0.6, 5)
	cam.fov = 45
	cam.current = true
	add(root, cam, root)

	var floor := MeshInstance3D.new()
	floor.name = "Floor"
	var plane := PlaneMesh.new()
	plane.size = Vector2(10, 10)
	floor.mesh = plane
	floor.position = Vector3(0, -0.7, 0)
	var fm := StandardMaterial3D.new()
	fm.albedo_texture = load("res://checker.png")
	floor.material_override = fm
	add(root, floor, root)

	var colors := [Color(0.85, 0.2, 0.15), Color(0.3, 0.75, 0.35), Color(0.25, 0.4, 0.9), Color(0.9, 0.9, 0.9), Color.WHITE]
	for i in colors.size():
		var mi := MeshInstance3D.new()
		mi.name = "Ball%d" % i
		var sm := SphereMesh.new()
		sm.radius = 0.55
		sm.height = 1.1
		sm.radial_segments = 16
		sm.rings = 8
		mi.mesh = sm
		mi.position = Vector3((i - 2) * 1.25, 0, 0)
		var m := StandardMaterial3D.new()
		m.albedo_color = colors[i]
		if i == 4:
			m.albedo_texture = load("res://models/Fox_0.png") if ResourceLoader.exists("res://models/Fox_0.png") else load("res://checker.png")
		mi.material_override = m
		add(root, mi, root)

	var packed := PackedScene.new()
	packed.pack(root)
	ResourceSaver.save(packed, "res://colortest.tscn")
	print("saved res://colortest.tscn")
	quit(0)
