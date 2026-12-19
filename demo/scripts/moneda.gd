# Una moneda que gira y flota.
extends Node3D

@export var giro := 3.0
var t := 0.0


func _ready():
	t = randf() * TAU


func _process(delta):
	t += delta
	rotate_y(giro * delta)
	position.y = 0.45 + sin(t * 3.0) * 0.08
