SOLIN_VOLUME ?= solin-data

.PHONY: build run

build:
	docker build --platform linux/arm64 -t solin-vm .

run: build
	docker run --rm -it --platform linux/arm64 --network none -v "$(SOLIN_VOLUME):/data" solin-vm
