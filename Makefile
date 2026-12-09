# Keep an omitted GUI volume distinct from an explicitly selected Docker volume.
ifneq ($(origin SOLIN_VOLUME),undefined)
GUI_VOLUME = $(SOLIN_VOLUME)
endif
SOLIN_VOLUME ?= solin-data
SSH_PUBLIC_KEY ?= $(HOME)/.ssh/id_ed25519.pub
export SOLIN_SSH_PORT SSH_PUBLIC_KEY DEV_SSH_PUBLIC_KEY
export SOLIN_PEER SOLIN_PEER_LINK
export SOLIN_VOLUME SOLIN_VNC_PORT SOLIN_WEB_PORT SOLIN_GUI_OPEN SOLIN_FILM SOLIN_GPU SOLIN_GPU_LOG SOLIN_GPU_WINDOWS SOLIN_RESOLUTION
export SOLIN_ACCEL SOLIN_QEMU SOLIN_IMPORT_VOLUME SOLIN_HVF_NETWORK SOLIN_HVF_INSTALL_DIR SOLIN_HVF_DISPLAY
export SOLIN_CPUS SOLIN_HVF_VIDEO SOLIN_HVF_VIDEO_WIDTH

NAME ?= hello
PROGRAM ?=

export PROGRAM NAME
ifdef PROGRAM
PROGRAM_MOUNT = --mount "type=bind,source=$$(realpath "$$PROGRAM"),target=/input.elf,readonly"
PROGRAM_INPUT = /input.elf
endif

.PHONY: build build-hvf run gui install peer-a peer-b

build:
	docker build --platform linux/arm64 -t solin-vm .

build-hvf:
	@sh tools/build-hvf.sh

run: build
	docker run --rm -it --platform linux/arm64 --network none --env SOLIN_CPUS -v "$(SOLIN_VOLUME):/data" solin-vm

# The GUI regression tests can replay a workload against a frozen guest image.
GUI_BUILD = $(if $(SOLIN_TEST_IMAGE),,build)
ifneq ($(strip $(SOLIN_FILM)),)
gui: install-film
endif

.PHONY: install-film
install-film: $(GUI_BUILD)
	@if [ -n "$$SOLIN_FILM" ] && ! [ -f "$$SOLIN_FILM" ] ; then echo "Supply an existing MP4 file with SOLIN_FILM=path." >&2; exit 1; fi
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-film.Dockerfile --output "type=local,dest=$$files" .; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/film-assets,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" install-film

gui: $(GUI_BUILD)
	@SOLIN_VOLUME="$(GUI_VOLUME)" sh tools/gui.sh

peer-a peer-b: build
	docker run --rm -it --platform linux/arm64 --network none \
		-v "$(SOLIN_VOLUME)-$@:/data" -v "$(SOLIN_VOLUME)-link:/link" solin-vm $@

.PHONY: lan lan-a lan-b
lan:
	docker build --platform linux/arm64 -f tools/lan.Dockerfile -t solin-lan .
	docker run --rm --name "$(SOLIN_VOLUME)-lan" --network none \
		--cap-add NET_ADMIN --device /dev/net/tun solin-lan

lan-a lan-b: build
	docker run --rm -it --platform linux/arm64 --network "container:$(SOLIN_VOLUME)-lan" \
		--device /dev/net/tun -v "$(SOLIN_VOLUME)-$@:/data" solin-vm $@

install:
ifdef PROGRAM
	@if [ ! -f "$$PROGRAM" ] || [ ! -r "$$PROGRAM" ]; then \
		printf 'Cannot read program file: %s\n' "$$PROGRAM" >&2; \
		printf 'Supply an existing ARM64 executable, or omit PROGRAM to install the sample.\n' >&2; \
		exit 1; \
	fi
endif
	$(MAKE) build
	docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
		$(PROGRAM_MOUNT) \
		solin-vm install "$$NAME" $(PROGRAM_INPUT)

.PHONY: install-file
export FILE
install-file:
	@test -n "$$FILE" && test -f "$$FILE" && test -r "$$FILE" || { echo "Supply an existing library or data file with FILE=path." >&2; exit 1; }
	$(MAKE) build
	docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
		--mount "type=bind,source=$$(realpath "$$FILE"),target=/input,readonly" \
		solin-vm install-file "$$NAME" /input

.PHONY: install-htop
install-htop: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/htop.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/htop-files,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" install-htop

.PHONY: ssh-vm install-dropbear
ssh-vm: $(GUI_BUILD)
	@set -eu; tty=; if [ -t 0 ]; then tty=-t; fi; \
		exec docker run --rm -i $$tty --platform linux/arm64 \
			--publish "127.0.0.1:$${SOLIN_SSH_PORT:-2222}:2222" -v "$$SOLIN_VOLUME:/data" \
			"$${SOLIN_TEST_IMAGE:-solin-vm}" ssh-vm

install-dropbear: $(GUI_BUILD)
	@sh tools/install-dropbear.sh

.PHONY: install-ssh-client
install-ssh-client: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 --target ssh-client-apps -f tools/linux-apps.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-ssh-client-apps,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-rsync
install-rsync: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-rsync.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-rsync,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-tmux
install-tmux: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-tmux.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-tmux,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-xeyes
install-xeyes: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-xeyes.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-xeyes,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-galculator
install-galculator: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-gtk.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-gtk,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-mpv
install-mpv: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-mpv.Dockerfile --output "type=local,dest=$$files" .; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-mpv,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-xmessage install-xterm install-xedit install-xapps
install-xmessage install-xterm: XAPPS_STAGE=terminals
install-xedit install-xapps: XAPPS_STAGE=all-apps
install-xmessage install-xterm install-xedit install-xapps: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-xapps.Dockerfile --target "$(XAPPS_STAGE)" --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-xapps,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-linux-apps install-tar install-sqlite3 install-curl
install-linux-apps install-tar install-sqlite3 install-curl: build
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 -f tools/linux-apps.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-apps,readonly" solin-vm $@

.PHONY: install-linux-dev-apps install-dash install-make install-git
install-linux-dev-apps install-dash install-make install-git: $(GUI_BUILD)
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 --target dev-apps -f tools/linux-apps.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-dev-apps,readonly" "$${SOLIN_TEST_IMAGE:-solin-vm}" $@

.PHONY: install-runtime-apps install-nginx install-runtime-curl install-git-https install-python3
install-runtime-apps install-nginx install-runtime-curl install-git-https install-python3: build
	@set -eu; files=$$(mktemp -d); trap 'rm -rf "$$files"' EXIT; \
		docker build --platform linux/arm64 --target runtime-apps -f tools/linux-apps.Dockerfile --output "type=local,dest=$$files" tools; \
		docker run --rm --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" \
			--mount "type=bind,source=$$files,target=/linux-runtime-apps,readonly" solin-vm $@
