# Builds the demo scene (main.tscn) from code, so it can be regenerated headless:
#   godot --headless --path demo --script res://build_demo.gd
extends SceneTree


func mat(color: Color, tex: Texture2D = null) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = color
	m.albedo_texture = tex
	return m


func add(parent: Node, child: Node, root: Node) -> Node:
	parent.add_child(child)
	child.owner = root
	return child


func _init() -> void:
	var root := Node3D.new()
	root.name = "Demo"

	var env := WorldEnvironment.new()
	env.name = "Env"
	env.environment = Environment.new()
	env.environment.background_mode = Environment.BG_COLOR
	env.environment.background_color = Color(0.12, 0.14, 0.22)
	env.environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.environment.ambient_light_color = Color(0.35, 0.35, 0.45)
	add(root, env, root)

	var sun := DirectionalLight3D.new()
	sun.name = "Sun"
	sun.rotation_degrees = Vector3(-50, -30, 0)
	sun.light_color = Color(1, 0.95, 0.85)
	add(root, sun, root)

	var cam := Camera3D.new()
	cam.name = "Camera"
	cam.position = Vector3(0, 2.5, 6)
	cam.rotation_degrees = Vector3(-20, 0, 0)
	cam.fov = 60
	cam.current = true
	add(root, cam, root)

	var floor := MeshInstance3D.new()
	floor.name = "Floor"
	var plane := PlaneMesh.new()
	plane.size = Vector2(8, 8)
	plane.subdivide_width = 3
	plane.subdivide_depth = 3
	floor.mesh = plane
	floor.material_override = mat(Color.WHITE, load("res://checker.png"))
	add(root, floor, root)

	var pivot := Node3D.new()
	pivot.name = "Pivot"
	pivot.position = Vector3(0, 1, 0)
	add(root, pivot, root)

	var cube := MeshInstance3D.new()
	cube.name = "Cube"
	cube.mesh = BoxMesh.new()
	cube.material_override = mat(Color(0.9, 0.25, 0.2))
	add(pivot, cube, root)

	var moon := MeshInstance3D.new()
	moon.name = "Moon"
	var sphere := SphereMesh.new()
	sphere.radius = 0.35
	sphere.height = 0.7
	sphere.radial_segments = 16
	sphere.rings = 8
	moon.mesh = sphere
	moon.position = Vector3(1.8, 0, 0)
	moon.material_override = mat(Color(0.3, 0.8, 0.4))
	add(pivot, moon, root)

	var ring := MeshInstance3D.new()
	ring.name = "Ring"
	var torus := TorusMesh.new()
	torus.inner_radius = 0.4
	torus.outer_radius = 0.6
	torus.rings = 16
	torus.ring_segments = 8
	ring.mesh = torus
	ring.position = Vector3(-2.2, 0.6, -1)
	ring.material_override = mat(Color(0.95, 0.8, 0.2))
	add(root, ring, root)

	var player := AnimationPlayer.new()
	player.name = "AnimationPlayer"
	add(root, player, root)

	var lib := AnimationLibrary.new()
	var spin := Animation.new()
	spin.length = 4.0
	spin.loop_mode = Animation.LOOP_LINEAR
	var t := spin.add_track(Animation.TYPE_ROTATION_3D)
	spin.track_set_path(t, NodePath("Pivot"))
	for i in 5:
		spin.rotation_track_insert_key(t, i * 1.0, Quaternion(Vector3.UP, -i * PI / 2))
	t = spin.add_track(Animation.TYPE_ROTATION_3D)
	spin.track_set_path(t, NodePath("Pivot/Cube"))
	for i in 5:
		spin.rotation_track_insert_key(t, i * 1.0, Quaternion(Vector3(1, 1, 0).normalized(), i * PI / 2))
	t = spin.add_track(Animation.TYPE_POSITION_3D)
	spin.track_set_path(t, NodePath("Ring"))
	spin.position_track_insert_key(t, 0.0, Vector3(-2.2, 0.6, -1))
	spin.position_track_insert_key(t, 2.0, Vector3(-2.2, 1.8, -1))
	spin.position_track_insert_key(t, 4.0, Vector3(-2.2, 0.6, -1))
	lib.add_animation("spin", spin)

	var bounce := Animation.new()
	bounce.length = 1.0
	bounce.loop_mode = Animation.LOOP_LINEAR
	t = bounce.add_track(Animation.TYPE_SCALE_3D)
	bounce.track_set_path(t, NodePath("Pivot/Cube"))
	bounce.scale_track_insert_key(t, 0.0, Vector3.ONE)
	bounce.scale_track_insert_key(t, 0.5, Vector3(1.4, 0.6, 1.4))
	bounce.scale_track_insert_key(t, 1.0, Vector3.ONE)
	lib.add_animation("bounce", bounce)
	player.add_animation_library("", lib)
	player.autoplay = "spin"

	var packed := PackedScene.new()
	packed.pack(root)
	ResourceSaver.save(packed, "res://main.tscn")
	print("saved res://main.tscn")
	quit(0)
