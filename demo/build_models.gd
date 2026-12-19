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

	var packed := PackedScene.new()
	packed.pack(root)
	ResourceSaver.save(packed, "res://models.tscn")
	print("saved res://models.tscn")
	quit(0)
