FQBN ?= esp8266:esp8266:generic:xtal=80,eesz=4M2M,FlashMode=dio
BAUD ?= 115200
PORT ?= /dev/ttyUSB0
HOST ?= root@192.168.1.42

.PHONY: all test build daemon firmware flash deploy clean

all: test build

test:
	cd daemon && go test -v ./...
	python3 tools/display-ctl.py config --tab 0 --rot 1 --invert 0 --on 1 >/dev/null

build: daemon firmware
	cd dist && shasum -a 256 crumpet-displayd-armv7 esp8266_st7735.bin > SHA256SUMS

daemon:
	mkdir -p dist
	cd daemon && CGO_ENABLED=0 GOOS=linux GOARCH=arm GOARM=7 \
		go build -trimpath -ldflags="-s -w" -o ../dist/crumpet-displayd-armv7 .

firmware:
	mkdir -p dist /tmp/esp8266_st7735_build
	arduino-cli compile --warnings all --fqbn $(FQBN) \
		--output-dir /tmp/esp8266_st7735_build firmware/esp8266_st7735
	cp /tmp/esp8266_st7735_build/esp8266_st7735.ino.bin dist/esp8266_st7735.bin
	rm -rf /tmp/esp8266_st7735_build

flash: dist/esp8266_st7735.bin
	esptool --chip esp8266 --port $(PORT) --baud $(BAUD) \
		--before no-reset --after no-reset \
		write-flash --flash-mode dio --flash-size detect \
		0x00000 dist/esp8266_st7735.bin

deploy: dist/crumpet-displayd-armv7
	ssh $(HOST) 'cat > /data/techo5-linux/crumpet-displayd && chmod 0755 /data/techo5-linux/crumpet-displayd' < dist/crumpet-displayd-armv7
	ssh $(HOST) 'printf "#!/bin/sh\n/data/techo5-linux/crumpet-displayd -dev /dev/ttyMT0 -baud $(BAUD) >/dev/null 2>&1 &\n" > /data/techo5-linux/rc.local && chmod 0755 /data/techo5-linux/rc.local && killall crumpet-displayd 2>/dev/null || true; /data/techo5-linux/rc.local && sync'

clean:
	rm -rf dist
