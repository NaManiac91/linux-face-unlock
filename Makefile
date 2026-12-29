# ==============================================================================
# Makefile - Convenience wrapper for CMake build and installation
# ==============================================================================

BUILD_DIR ?= build
INSTALL_PREFIX ?= /usr/local

.PHONY: all build clean install uninstall package run gui status test test-unit

all: build

$(BUILD_DIR)/Makefile:
	cmake -B "$(BUILD_DIR)" -DCMAKE_INSTALL_PREFIX="$(INSTALL_PREFIX)" -DCMAKE_BUILD_TYPE=Release

build: $(BUILD_DIR)/Makefile
	cmake --build "$(BUILD_DIR)" -j$$(nproc)

clean:
	rm -rf "$(BUILD_DIR)"

install: build
	sudo cmake --install "$(BUILD_DIR)"

uninstall:
	@test -n "$(INSTALL_PREFIX)" || { echo "Refusing to uninstall with empty INSTALL_PREFIX"; exit 1; }
	sudo rm -f "$(INSTALL_PREFIX)/bin/linux-face-unlock"
	sudo rm -f "$(INSTALL_PREFIX)/bin/linux-face-unlock-gui"
	sudo rm -f "$(INSTALL_PREFIX)/share/applications/linux-face-unlock.desktop"
	sudo rm -rf "$(INSTALL_PREFIX)/share/linux-face-unlock"
	sudo rm -f "$(INSTALL_PREFIX)/lib/systemd/user/linux-face-unlock.service"

package: build
	cd "$(BUILD_DIR)" && cpack -G DEB

run: build
	"./$(BUILD_DIR)/linux-face-unlock" --daemon

gui: build
	"./$(BUILD_DIR)/linux-face-unlock-gui"

status: build
	"./$(BUILD_DIR)/linux-face-unlock" --status

test-unit: build
	"./$(BUILD_DIR)/test_multi_de"

test: build
	"./$(BUILD_DIR)/test_multi_de"
	"./$(BUILD_DIR)/linux-face-unlock" --test
