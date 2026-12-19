# El jugador: se mueve con la cruceta y anda mientras se mueve.
extends Node3D

@export var velocidad := 2.5
@export var limite := 3.4

@onready var anim = $CesiumMan/AnimationPlayer
var andando := false


func _process(delta):
	var dir := Input.get_vector("ui_left", "ui_right", "ui_up", "ui_down")
	if dir.length() > 0.1:
		position.x = clamp(position.x + dir.x * velocidad * delta, -limite, limite)
		position.z = clamp(position.z + dir.y * velocidad * delta, -limite, limite)
		rotation.y = atan2(dir.x, dir.y)
		if not andando:
			anim.play("Animation")
			andando = true
	elif andando:
		anim.stop()
		andando = false


func parar():
	anim.stop()
	andando = false
	set_process(false)
