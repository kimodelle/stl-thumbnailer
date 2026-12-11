# SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors
# SPDX-License-Identifier: MIT
#
# Local build fallback for systems without CMake. The standard KDE build is
# CMakeLists.txt + ECM; both install the same plugin.
#
#   make
#   sudo make install
#
# Requires Qt 6 and KIO (KF6) development headers. On Arch:
#   sudo pacman -S base-devel qt6-base kio

PLUGIN     := stlthumbnail
BUILD_DIR  := build
SOURCES    := src/objmesh.cpp src/stepmesh.cpp src/stlmesh.cpp src/stlrenderer.cpp src/stlthumbnail.cpp
OBJECTS    := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(SOURCES))

CXX        ?= g++
PKG_CONFIG ?= pkg-config

# "moc" in PATH may belong to Qt 5; always use the moc of the Qt 6 install.
QT_LIBEXECS := $(shell qmake6 -query QT_INSTALL_LIBEXECS 2>/dev/null)
MOC         ?= $(if $(QT_LIBEXECS),$(QT_LIBEXECS)/moc,moc)

QT_CFLAGS  := $(shell $(PKG_CONFIG) --cflags Qt6Core Qt6Gui 2>/dev/null)
QT_LIBS    := $(shell $(PKG_CONFIG) --libs Qt6Core Qt6Gui 2>/dev/null)

# KIO 6 does not always ship pkg-config files; fall back to the standard
# include and library locations used by every major distribution.
KIO_CFLAGS := $(shell $(PKG_CONFIG) --cflags KF6KIOGui 2>/dev/null || echo -I/usr/include/KF6/KIOGui -I/usr/include/KF6/KIOCore -I/usr/include/KF6/KIO)
KIO_LIBS   := $(shell $(PKG_CONFIG) --libs KF6KIOGui 2>/dev/null || echo -lKF6KIOGui -lKF6KIOCore)

COREADDONS_CFLAGS := $(shell $(PKG_CONFIG) --cflags KF6CoreAddons 2>/dev/null || echo -I/usr/include/KF6/KCoreAddons)
COREADDONS_LIBS   := $(shell $(PKG_CONFIG) --libs KF6CoreAddons 2>/dev/null || echo -lKF6CoreAddons)

CPPFLAGS   += $(QT_CFLAGS) $(KIO_CFLAGS) $(COREADDONS_CFLAGS)
CXXFLAGS   += -std=c++17 -O2 -fPIC -Wall -Wextra
LDLIBS     := $(QT_LIBS) $(KIO_LIBS) $(COREADDONS_LIBS)

PLUGIN_DIR ?= $(shell qmake6 -query QT_INSTALL_PLUGINS 2>/dev/null || echo /usr/lib/qt6/plugins)
DESTDIR    ?=

.PHONY: all clean install uninstall

all: $(BUILD_DIR)/$(PLUGIN).so

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/stlthumbnail.moc: src/stlthumbnail.cpp | $(BUILD_DIR)
	$(MOC) $(CPPFLAGS) $< -o $@

$(BUILD_DIR)/stlthumbnail.o: $(BUILD_DIR)/stlthumbnail.moc

$(BUILD_DIR)/$(PLUGIN).so: $(OBJECTS)
	$(CXX) -shared -Wl,--no-undefined -o $@ $(OBJECTS) $(LDLIBS)

install: $(BUILD_DIR)/$(PLUGIN).so
	install -Dm755 $(BUILD_DIR)/$(PLUGIN).so $(DESTDIR)$(PLUGIN_DIR)/kf6/thumbcreator/$(PLUGIN).so

uninstall:
	rm -f $(DESTDIR)$(PLUGIN_DIR)/kf6/thumbcreator/$(PLUGIN).so

clean:
	rm -rf $(BUILD_DIR)
