# GDSi scene exporter: dumps a Godot 4 scene to JSON for tools/pack.py.
#
#   godot --headless --path <project> --script res://export_scene.gd -- <scene.tscn> <out_dir>
#
# Writes <out_dir>/<scene>.json and the textures it uses as <out_dir>/tex/<n>.png.
# Exports: node tree (Node3D, MeshInstance3D, Camera3D, DirectionalLight3D, OmniLight3D,
# AnimationPlayer, Skeleton3D, AudioStreamPlayer(3D), Control nodes), mesh surfaces, materials,
# animations, sounds (as paths to their source files) and fonts (<out_dir>/fonts/<n>.<ext>).
#
# Controls are laid out by Godot in a 256 x 192 root viewport (the DS touch screen), one frame
# after the scene enters the tree, so anchors and containers have settled.
extends SceneTree

var out_dir := ""
var nodes := []
var meshes := []
var mesh_ids := {}
var materials := []
var mat_ids := {}
var textures := []
var tex_ids := {}
var node_index := {}
var skinned := []  # [node record, MeshInstance3D] resolved after the walk
var sounds := []
var sound_ids := {}
var fonts := []
var font_ids := {}
var ui_images := []
var scene_path := ""
var scene_root: Node
var frame := 0
var scripts := []          # [{path, source}]
var script_ids := {}       # Script -> index
var script_info := {}      # Node -> {script, vars}
var connections := []      # [source Node, signal, target Node, method] made in the editor

const UI_SIZE := Vector2i(256, 192)


func _init() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() < 2:
		printerr("usage: -- <scene.tscn> <out_dir>")
		quit(1)
		return
	scene_path = args[0]
	if not scene_path.begins_with("res://"):
		scene_path = "res://" + scene_path
	out_dir = args[1]
	DirAccess.make_dir_recursive_absolute(out_dir.path_join("tex"))
	DirAccess.make_dir_recursive_absolute(out_dir.path_join("fonts"))

	var packed: PackedScene = load(scene_path)
	if packed == null:
		printerr("cannot load ", scene_path)
		quit(1)
		return
	scene_root = packed.instantiate()
	_take_scripts()
	# keep animations at their rest pose: an autoplaying AnimationPlayer would move nodes before the export
	for ap in scene_root.find_children("*", "AnimationPlayer", true, false):
		ap.callback_mode_process = AnimationMixer.ANIMATION_CALLBACK_MODE_PROCESS_MANUAL
	# the headless root window ignores a size, so the scene goes in a 256 x 192 SubViewport
	var vp := SubViewport.new()
	vp.size = UI_SIZE
	get_root().add_child(vp)
	vp.add_child(scene_root)


func _process(_delta: float) -> bool:
	frame += 1
	if frame == 2:
		_export()
		quit(0)
	return false


func _export() -> void:
	var root := scene_root
	_walk(root, -1)
	for pair in skinned:
		_export_skin(pair[0], pair[1])
	var anims := []
	for i in nodes.size():
		var n: Dictionary = nodes[i]
		if n.type == "AnimationPlayer":
			anims.append_array(_export_player(n["_obj"], i))
	for c in connections:
		if node_index.has(c[0]) and node_index.has(c[2]):
			var rec: Dictionary = nodes[node_index[c[0]]]
			if not rec.has("connections"):
				rec["connections"] = []
			rec["connections"].append({"signal": c[1], "target": node_index[c[2]], "method": c[3]})
	for n in nodes:
		n.erase("_obj")
	for f in fonts:
		f.erase("_res")

	var doc := {
		"scene": scene_path,
		"nodes": nodes,
		"meshes": meshes,
		"materials": materials,
		"textures": textures,
		"animations": anims,
		"environment": _export_env(root),
		"sounds": sounds,
		"fonts": fonts,
		"ui_images": ui_images,
		"ui_size": [UI_SIZE.x, UI_SIZE.y],
		"scripts": scripts,
		"input_actions": _input_actions(),
	}
	var f := FileAccess.open(out_dir.path_join(scene_path.get_file().get_basename() + ".json"), FileAccess.WRITE)
	f.store_string(JSON.stringify(doc, "  "))
	f.close()
	print("exported %d nodes, %d meshes, %d materials, %d textures, %d animations, %d sounds, %d fonts, %d scripts" % [
		nodes.size(), meshes.size(), materials.size(), textures.size(), anims.size(), sounds.size(), fonts.size(),
		scripts.size()])


# Scripts run on the DS, not here: they are recorded (with the values set in the inspector and the
# signal connections made in the editor) and taken off the nodes before the scene enters the tree.
func _take_scripts() -> void:
	var all: Array[Node] = [scene_root]
	all.append_array(scene_root.find_children("*", "", true, false))
	for n in all:
		for sig in n.get_signal_list():
			for c in n.get_signal_connection_list(sig.name):
				if c.flags & CONNECT_PERSIST and c.callable.get_object() is Node:
					connections.append([n, String(sig.name), c.callable.get_object(), String(c.callable.get_method())])
	for n in all:
		var sc: Script = n.get_script()
		if sc == null:
			continue
		if not script_ids.has(sc):
			var path := sc.resource_path
			if path == "" or path.contains("::"):
				path = "%s (%s)" % [scene_path.get_file(), n.name]
			script_ids[sc] = scripts.size()
			scripts.append({"path": path.trim_prefix("res://"), "source": sc.source_code})
		var vars := {}
		for p in sc.get_script_property_list():
			if p.usage & PROPERTY_USAGE_STORAGE:
				var v = _script_value(n.get(p.name))
				if v != null:
					vars[p.name] = v
		script_info[n] = {"script": script_ids[sc], "vars": vars}
	for n in script_info:
		n.set_script(null)


func _script_value(v):
	match typeof(v):
		TYPE_BOOL, TYPE_INT, TYPE_FLOAT, TYPE_STRING:
			return v
		TYPE_STRING_NAME, TYPE_NODE_PATH:
			return String(v)
		TYPE_VECTOR3, TYPE_VECTOR3I:
			return {"type": "Vector3", "v": [v.x, v.y, v.z]}
		TYPE_VECTOR2, TYPE_VECTOR2I:
			return {"type": "Vector2", "v": [v.x, v.y]}
	return null


func _input_actions() -> Dictionary:
	var out := {}
	for a in InputMap.get_actions():
		var evs := []
		for e in InputMap.action_get_events(a):
			if e is InputEventJoypadButton:
				evs.append({"joy": e.button_index})
			elif e is InputEventJoypadMotion:
				evs.append({"axis": e.axis, "dir": signf(e.axis_value)})
			elif e is InputEventKey:
				evs.append({"key": e.physical_keycode if e.physical_keycode != 0 else e.keycode})
			elif e is InputEventMouseButton:
				evs.append({"mouse": e.button_index})
		out[String(a)] = evs
	return out


func _xform(n: Node3D) -> Dictionary:
	var q := n.quaternion
	return {
		"pos": [n.position.x, n.position.y, n.position.z],
		"rot": [q.x, q.y, q.z, q.w],
		"scale": [n.scale.x, n.scale.y, n.scale.z],
	}


func _walk(n: Node, parent: int) -> void:
	var rec := {"name": String(n.name), "parent": parent, "type": "Node", "_obj": n}
	if n is Node3D:
		rec.type = "Node3D"
		rec.merge(_xform(n))
		rec["visible"] = n.visible
	if n is MeshInstance3D and n.mesh != null:
		rec.type = "MeshInstance3D"
		rec["mesh"] = _export_mesh(n.mesh)
		var ov := []
		for s in n.mesh.get_surface_count():
			var m: Material = n.get_surface_override_material(s)
			if m == null and n.material_override != null:
				m = n.material_override
			ov.append(_export_material(m) if m != null else -1)
		rec["materials"] = ov
		for surf in meshes[rec["mesh"]].surfaces:
			if surf.has("bones"):
				skinned.append([rec, n])
				break
	elif n is Skeleton3D:
		rec.type = "Skeleton3D"
		var bones := []
		for b in n.get_bone_count():
			var q: Quaternion = n.get_bone_pose_rotation(b)
			var p: Vector3 = n.get_bone_pose_position(b)
			var sc: Vector3 = n.get_bone_pose_scale(b)
			bones.append({"name": n.get_bone_name(b), "parent": n.get_bone_parent(b),
				"pos": [p.x, p.y, p.z], "rot": [q.x, q.y, q.z, q.w], "scale": [sc.x, sc.y, sc.z]})
		rec["bones"] = bones
	elif n is Camera3D:
		rec.type = "Camera3D"
		rec["fov"] = n.fov
		rec["near"] = n.near
		rec["far"] = n.far
		rec["current"] = n.current
	elif n is DirectionalLight3D:
		rec.type = "DirectionalLight3D"
		rec["color"] = _col(n.light_color)
		rec["energy"] = n.light_energy
	elif n is OmniLight3D:
		rec.type = "OmniLight3D"
		rec["color"] = _col(n.light_color)
		rec["energy"] = n.light_energy
		rec["range"] = n.omni_range
	elif n is AnimationPlayer:
		rec.type = "AnimationPlayer"
		rec["autoplay"] = String(n.autoplay)
	elif n is AudioStreamPlayer or n is AudioStreamPlayer2D or n is AudioStreamPlayer3D:
		rec.type = "AudioStreamPlayer3D" if n is AudioStreamPlayer3D else "AudioStreamPlayer"
		rec["sound"] = _export_sound(n.stream)
		rec["volume_db"] = n.volume_db
		rec["pitch"] = n.pitch_scale
		rec["autoplay"] = n.autoplay
		if n is AudioStreamPlayer3D:
			rec["unit_size"] = n.unit_size
			rec["max_distance"] = n.max_distance
	elif n is Control:
		_export_control(n, rec)
	if script_info.has(n):
		rec["script"] = script_info[n].script
		rec["script_vars"] = script_info[n].vars
	var idx := nodes.size()
	nodes.append(rec)
	node_index[n] = idx
	for c in n.get_children():
		_walk(c, idx)


func _mat(t: Transform3D) -> Array:
	# rows of the DS 4x3 matrix: the basis axes, then the origin
	return [t.basis.x.x, t.basis.x.y, t.basis.x.z, t.basis.y.x, t.basis.y.y, t.basis.y.z,
		t.basis.z.x, t.basis.z.y, t.basis.z.z, t.origin.x, t.origin.y, t.origin.z]


func _export_skin(rec: Dictionary, mi: MeshInstance3D) -> void:
	var skel := mi.get_node_or_null(mi.skeleton) as Skeleton3D
	if skel == null or not node_index.has(skel):
		return
	rec["skeleton"] = node_index[skel]
	var binds := []
	var skin: Skin = mi.skin
	if skin == null:
		# Godot's default: one bind per bone, at the inverse of the bone's global rest
		for b in skel.get_bone_count():
			binds.append({"bone": b, "inverse": _mat(skel.get_bone_global_rest(b).affine_inverse())})
	else:
		for i in skin.get_bind_count():
			var b := skin.get_bind_bone(i)
			if b < 0:
				b = skel.find_bone(skin.get_bind_name(i))
			binds.append({"bone": b, "inverse": _mat(skin.get_bind_pose(i))})
	rec["binds"] = binds


func _export_sound(st: AudioStream) -> int:
	if st == null:
		return -1
	if sound_ids.has(st):
		return sound_ids[st]
	var rec := {"file": "", "loop": false, "loop_begin": 0, "loop_end": -1, "mix_rate": 0}
	if st.resource_path != "" and not st.resource_path.contains("::"):
		rec.file = ProjectSettings.globalize_path(st.resource_path)
	if st is AudioStreamWAV:
		rec.loop = st.loop_mode != AudioStreamWAV.LOOP_DISABLED
		rec.loop_begin = st.loop_begin   # in samples
		rec.loop_end = st.loop_end
		rec.mix_rate = st.mix_rate
	elif st is AudioStreamOggVorbis or st is AudioStreamMP3:
		rec.loop = st.loop
		rec["loop_offset"] = st.loop_offset  # in seconds
	if rec.file == "":
		printerr("sound without a source file (embedded streams are not supported): ", st)
	var id := sounds.size()
	sounds.append(rec)
	sound_ids[st] = id
	return id


func _export_font(c: Control, size: int) -> int:
	var f: Font = c.get_theme_font("font")
	var base: Font = f
	if f is FontVariation and f.base_font != null:
		base = f.base_font
	if not (base is FontFile):
		base = ThemeDB.fallback_font
	var key := [base, size]
	if font_ids.has(key):
		return font_ids[key]
	var path := ""
	var data: PackedByteArray = base.data
	if data.size() > 0:
		var magic := data.slice(0, 4).get_string_from_ascii()
		var ext := "woff2" if magic == "wOF2" else "woff" if magic == "wOFF" else "otf" if magic == "OTTO" else "ttf"
		path = "fonts/%d.%s" % [font_ids.size(), ext]
		var fa := FileAccess.open(out_dir.path_join(path), FileAccess.WRITE)
		fa.store_buffer(data)
		fa.close()
	var id := fonts.size()
	fonts.append({"file": path, "size": size, "name": base.get_font_name(), "_res": base})
	font_ids[key] = id
	return id


func _stylebox(sb: StyleBox) -> Dictionary:
	if sb is StyleBoxFlat:
		return {"bg": _col(sb.bg_color), "border": _col(sb.border_color),
			"border_width": [sb.border_width_left, sb.border_width_top, sb.border_width_right, sb.border_width_bottom],
			"draw_center": sb.draw_center, "radius": sb.corner_radius_top_left}
	return {}


func _export_control(c: Control, rec: Dictionary) -> void:
	rec.type = "Control"
	var r := c.get_global_rect()
	rec["rect"] = [r.position.x, r.position.y, r.size.x, r.size.y]
	rec["visible"] = c.visible
	var m := c.modulate * c.self_modulate
	var p := c.get_parent()
	while p != null:
		if p is CanvasItem:
			m *= p.modulate
		p = p.get_parent()
	rec["modulate"] = _col(m)
	if c is Button:
		rec.type = "Button"
		rec["text"] = c.text
		var fs: int = c.get_theme_font_size("font_size")
		rec["font"] = _export_font(c, fs)
		rec["font_color"] = _col(c.get_theme_color("font_color"))
		rec["font_pressed_color"] = _col(c.get_theme_color("font_pressed_color"))
		rec["style"] = _stylebox(c.get_theme_stylebox("normal"))
		rec["style_pressed"] = _stylebox(c.get_theme_stylebox("pressed"))
		rec["halign"] = c.alignment
		rec["valign"] = 1
	elif c is Label:
		rec.type = "Label"
		rec["text"] = c.text
		var fs: int = c.get_theme_font_size("font_size")
		rec["font"] = _export_font(c, fs)
		rec["font_color"] = _col(c.get_theme_color("font_color"))
		rec["halign"] = c.horizontal_alignment
		rec["valign"] = c.vertical_alignment
		rec["wrap"] = c.autowrap_mode != TextServer.AUTOWRAP_OFF
		rec["line_spacing"] = c.get_theme_constant("line_spacing")
		rec["style"] = _stylebox(c.get_theme_stylebox("normal"))
	elif c is ColorRect:
		rec.type = "ColorRect"
		rec["color"] = _col(c.color)
	elif c is TextureRect:
		rec.type = "TextureRect"
		rec["image"] = -1
		if c.texture != null:
			var img: Image = c.texture.get_image()
			if img != null:
				if img.is_compressed():
					img.decompress()
				var file := "tex/ui%d.png" % ui_images.size()
				img.save_png(out_dir.path_join(file))
				rec["image"] = ui_images.size()
				ui_images.append({"file": file, "stretch": c.stretch_mode})
	elif c is Panel or c is PanelContainer:
		rec.type = "Panel"
		rec["style"] = _stylebox(c.get_theme_stylebox("panel"))


func _col(c: Color) -> Array:
	return [c.r, c.g, c.b, c.a]


func _export_mesh(mesh: Mesh) -> int:
	if mesh_ids.has(mesh):
		return mesh_ids[mesh]
	var surfaces := []
	for s in mesh.get_surface_count():
		var arr: Array = mesh.surface_get_arrays(s)
		if arr.is_empty() or arr[Mesh.ARRAY_VERTEX] == null:
			continue
		var surf := {}
		surf["positions"] = _flat3(arr[Mesh.ARRAY_VERTEX])
		if arr[Mesh.ARRAY_NORMAL] != null:
			surf["normals"] = _flat3(arr[Mesh.ARRAY_NORMAL])
		if arr[Mesh.ARRAY_TEX_UV] != null:
			var uv := []
			for v in arr[Mesh.ARRAY_TEX_UV]:
				uv.append(v.x); uv.append(v.y)
			surf["uv"] = uv
		if arr[Mesh.ARRAY_COLOR] != null:
			var cs := []
			for c in arr[Mesh.ARRAY_COLOR]:
				cs.append(c.r); cs.append(c.g); cs.append(c.b)
			surf["colors"] = cs
		if arr[Mesh.ARRAY_INDEX] != null:
			surf["indices"] = Array(arr[Mesh.ARRAY_INDEX])
		if arr[Mesh.ARRAY_BONES] != null and arr[Mesh.ARRAY_WEIGHTS] != null:
			surf["bones"] = Array(arr[Mesh.ARRAY_BONES])
			surf["weights"] = Array(arr[Mesh.ARRAY_WEIGHTS])
		var m: Material = mesh.surface_get_material(s)
		surf["material"] = _export_material(m) if m != null else -1
		surfaces.append(surf)
	var id := meshes.size()
	meshes.append({"name": mesh.resource_name, "surfaces": surfaces})
	mesh_ids[mesh] = id
	return id


func _flat3(a) -> Array:
	var r := []
	for v in a:
		r.append(v.x); r.append(v.y); r.append(v.z)
	return r


func _export_material(m: Material) -> int:
	if mat_ids.has(m):
		return mat_ids[m]
	var rec := {"albedo": [1, 1, 1, 1], "texture": -1, "unshaded": false, "alpha": false,
		"cull": "back", "emission": [0, 0, 0], "emission_energy": 0.0, "vertex_color": false}
	if m is BaseMaterial3D:
		rec.albedo = _col(m.albedo_color)
		if m.albedo_texture != null:
			rec.texture = _export_texture(m.albedo_texture)
		rec.unshaded = m.shading_mode == BaseMaterial3D.SHADING_MODE_UNSHADED
		rec.alpha = m.transparency != BaseMaterial3D.TRANSPARENCY_DISABLED
		rec.cull = ["back", "front", "none"][m.cull_mode]
		rec.vertex_color = m.vertex_color_use_as_albedo
		if m.emission_enabled:
			rec.emission = [m.emission.r, m.emission.g, m.emission.b]  # sRGB, times emission_energy
			rec.emission_energy = m.emission_energy_multiplier
	var id := materials.size()
	materials.append(rec)
	mat_ids[m] = id
	return id


func _export_texture(t: Texture2D) -> int:
	if tex_ids.has(t):
		return tex_ids[t]
	var id := textures.size()
	var img := t.get_image()
	var file := "tex/%d.png" % id
	if img != null:
		if img.is_compressed():
			img.decompress()
		img.save_png(out_dir.path_join(file))
	textures.append({"file": file, "source": t.resource_path})
	tex_ids[t] = id
	return id


func _export_env(root: Node) -> Dictionary:
	# colours are sRGB as in the inspector; tools/pack.py does the lighting maths in linear space.
	# Without a WorldEnvironment, Godot clears to the project's default colour and adds no ambient.
	var clear: Color = ProjectSettings.get_setting("rendering/environment/defaults/default_clear_color", Color(0.3, 0.3, 0.3))
	var env := {"clear": [clear.r, clear.g, clear.b], "ambient_color": [0, 0, 0], "ambient_energy": 0.0,
		"tonemap": 0, "exposure": 1.0, "white": 1.0, "fog": false}
	for n in root.find_children("*", "WorldEnvironment", true, false):
		var e: Environment = n.environment
		if e == null:
			continue
		if e.background_mode == Environment.BG_COLOR:
			clear = e.background_color
			env.clear = [clear.r, clear.g, clear.b]
		var amb := Color.BLACK
		match e.ambient_light_source:
			Environment.AMBIENT_SOURCE_COLOR:
				amb = e.ambient_light_color
			Environment.AMBIENT_SOURCE_BG:
				amb = clear if e.background_mode == Environment.BG_COLOR else e.ambient_light_color
			Environment.AMBIENT_SOURCE_SKY:
				amb = e.ambient_light_color  # a sky has no single colour; the ambient colour stands in
		env.ambient_color = [amb.r, amb.g, amb.b]
		env.ambient_energy = e.ambient_light_energy if e.ambient_light_source != Environment.AMBIENT_SOURCE_DISABLED else 0.0
		env.tonemap = e.tonemap_mode
		env.exposure = e.tonemap_exposure
		env.white = e.tonemap_white
		env.fog = e.fog_enabled
	return env


func _export_player(p: AnimationPlayer, player_idx: int) -> Array:
	var out := []
	var base: Node = p.get_node(p.root_node)
	for lib_name in p.get_animation_library_list():
		var lib := p.get_animation_library(lib_name)
		for anim_name in lib.get_animation_list():
			var a: Animation = lib.get_animation(anim_name)
			var full := String(anim_name) if String(lib_name) == "" else "%s/%s" % [lib_name, anim_name]
			var tracks := []
			for t in a.get_track_count():
				var path := a.track_get_path(t)
				var target: Node = base.get_node_or_null(NodePath(path.get_concatenated_names()))
				if target == null or not node_index.has(target):
					continue
				var prop := ""
				var bone := -1
				var sub := String(path.get_concatenated_subnames())
				if target is Skeleton3D and sub != "":
					bone = target.find_bone(sub)
					if bone < 0:
						continue
				match a.track_get_type(t):
					Animation.TYPE_POSITION_3D: prop = "position"
					Animation.TYPE_ROTATION_3D: prop = "rotation"
					Animation.TYPE_SCALE_3D: prop = "scale"
					Animation.TYPE_VALUE:
						if bone < 0 and sub in ["position", "rotation", "scale", "visible"]:
							prop = sub
				if prop == "":
					continue
				var keys := []
				for k in a.track_get_key_count(t):
					var v = a.track_get_key_value(t, k)
					var val: Array
					if prop == "rotation":
						var q: Quaternion = v if v is Quaternion else Quaternion.from_euler(v)
						val = [q.x, q.y, q.z, q.w]
					elif prop == "visible":
						val = [1.0 if v else 0.0]
					else:
						val = [v.x, v.y, v.z]
					keys.append({"t": a.track_get_key_time(t, k), "v": val})
				tracks.append({"node": node_index[target], "bone": bone, "prop": prop, "keys": keys,
					"interp": a.track_get_interpolation_type(t)})
			out.append({"name": full, "player": player_idx, "length": a.length,
				"loop": a.loop_mode != Animation.LOOP_NONE, "tracks": tracks})
	return out
