# GDSi: build the viewer ROM (gdsi.nds) with BlocksDS.
#
#   make docker          build inside the official BlocksDS image (no local SDK needed)
#   make                 build with a local BlocksDS install
#   make scene           export + pack a Godot scene into nitrofs/scenes/demo.gsc
#                        (GODOT=path/to/godot PROJECT=godot/project/dir SCENE=main.tscn)

NAME          := gdsi
GAME_TITLE    := GDSi
GAME_SUBTITLE := Godot scenes on DS/DSi
GAME_AUTHOR   := GDSi
SOURCEDIRS    := source
NITROFSDIR    := nitrofs

BLOCKSDS ?= /opt/blocksds/core
-include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile

GODOT   ?= godot
PROJECT ?= demo
SCENE   ?= main.tscn
TEXMAX  ?= 128
EXPORT  := build/export

.PHONY: docker scene
docker:
	docker run --rm -u $$(id -u):$$(id -g) -v "$(CURDIR)":/work:Z -w /work skylyrac/blocksds:slim-latest \
		make BLOCKSDS=/opt/wonderful/thirdparty/blocksds/core

scene:
	cp tools/godot/export_scene.gd $(PROJECT)/
	$(GODOT) --headless --path $(PROJECT) --import >/dev/null 2>&1 || true
	$(GODOT) --headless --path $(PROJECT) --script res://export_scene.gd -- $(SCENE) $(abspath $(EXPORT))
	python3 tools/pack.py $(EXPORT)/$(basename $(notdir $(SCENE))).json nitrofs/scenes/demo.gsc --tex-max $(TEXMAX)
