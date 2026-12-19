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

	# skinned tentacle: a tall box on a 4-bone Skeleton3D, vertices blended between the two nearest bones
	var skel := Skeleton3D.new()
	skel.name = "Skeleton"
	skel.position = Vector3(2.6, 0, -1.2)
	add(root, skel, root)
	var seg := 0.75
	for b in 4:
		skel.add_bone("b%d" % b)
		if b > 0:
			skel.set_bone_parent(b, b - 1)
		skel.set_bone_rest(b, Transform3D(Basis(), Vector3(0, 0 if b == 0 else seg, 0)))
	skel.reset_bone_poses()
	var box := BoxMesh.new()
	box.size = Vector3(0.35, 3.0, 0.35)
	box.subdivide_height = 12
	var arr := box.get_mesh_arrays()
	var verts: PackedVector3Array = arr[Mesh.ARRAY_VERTEX]
	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	for i in verts.size():
		verts[i].y += 1.5
		var f := clampf(verts[i].y / seg, 0.0, 3.0)
		var b0 := mini(int(f), 3)
		var b1 := mini(b0 + 1, 3)
		var w1 := f - b0
		bones.append_array([b0, b1, 0, 0])
		weights.append_array([1.0 - w1, w1, 0.0, 0.0])
	arr[Mesh.ARRAY_VERTEX] = verts
	arr[Mesh.ARRAY_BONES] = bones
	arr[Mesh.ARRAY_WEIGHTS] = weights
	var am := ArrayMesh.new()
	am.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	var tentacle := MeshInstance3D.new()
	tentacle.name = "Tentacle"
	tentacle.mesh = am
	tentacle.material_override = mat(Color(0.6, 0.3, 0.9))
	var skin := Skin.new()
	for b in 4:
		skin.add_bind(b, Transform3D(Basis(), Vector3(0, b * seg, 0)).affine_inverse())
	tentacle.skin = skin
	add(skel, tentacle, root)
	tentacle.skeleton = NodePath("..")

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
	for b in [1, 2, 3]:
		t = spin.add_track(Animation.TYPE_ROTATION_3D)
		spin.track_set_path(t, NodePath("Skeleton:b%d" % b))
		for i in 9:
			var ang := deg_to_rad(28.0) * sin(i * PI / 4)
			spin.rotation_track_insert_key(t, i * 0.5, Quaternion(Vector3(0, 0, 1), ang))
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
