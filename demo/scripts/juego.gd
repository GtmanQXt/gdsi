# Recoge todas las monedas que puedas en 30 segundos.
extends Node3D

signal fin_de_partida(puntos)

const TIEMPO := 30.0

@onready var jugador = $Jugador
@onready var marcador = $UI/Marcador
@onready var reloj = $UI/Reloj
@onready var mensaje = $UI/Mensaje
@onready var sonido = $Moneda
var monedas := []
var puntos := 0
var record := 0
var tiempo := TIEMPO
var jugando := true


func _ready():
	monedas = $Monedas.get_children()
	for m in monedas:
		colocar(m)
	fin_de_partida.connect(_on_fin)
	actualizar()


func colocar(m):
	# lejos del jugador, para que haya que ir a buscarla
	var p := Vector3.ZERO
	for intento in 8:
		p = Vector3(randf_range(-3.0, 3.0), 0.45, randf_range(-3.0, 3.0))
		if p.distance_to(jugador.position) > 1.5:
			break
	m.position = p


func _process(delta):
	if not jugando:
		return
	tiempo -= delta
	if tiempo <= 0.0:
		tiempo = 0.0
		jugando = false
		fin_de_partida.emit(puntos)
	for m in monedas:
		var d = m.position - jugador.position
		d.y = 0
		if d.length() < 0.45:
			puntos += 1
			sonido.play()
			colocar(m)
			actualizar()
	reloj.text = "%02d" % ceil(tiempo)


func actualizar():
	marcador.text = "Monedas: %d" % puntos


func _on_fin(total):
	jugador.parar()
	record = max(record, total)
	mensaje.text = "¡Tiempo! %d monedas (récord %d)" % [total, record]


func _on_reiniciar_pressed():
	puntos = 0
	tiempo = TIEMPO
	jugando = true
	jugador.position = Vector3.ZERO
	jugador.set_process(true)
	for m in monedas:
		colocar(m)
	mensaje.text = "Cruceta: moverse"
	actualizar()
