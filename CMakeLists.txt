# SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.16)

project(stlthumbnail VERSION 1.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ECM 6.0 REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})

include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)

find_package(Qt6 REQUIRED COMPONENTS Core Gui)
# Component packages are used instead of the KF6 umbrella package so the build
# also works on distributions that do not ship KF6Config.cmake.
find_package(KF6CoreAddons REQUIRED)
find_package(KF6KIO REQUIRED)

# Installs into <plugin dir>/kf6/thumbcreator, where KIO looks for thumbnail
# creators. The plugin metadata is embedded from src/stlthumbnail.json by moc.
kcoreaddons_add_plugin(stlthumbnail
    INSTALL_NAMESPACE "kf6/thumbcreator"
    SOURCES
        src/objmesh.cpp
        src/stepmesh.cpp
        src/stlmesh.cpp
        src/stlrenderer.cpp
        src/stlthumbnail.cpp
)

target_link_libraries(stlthumbnail PRIVATE
    Qt6::Gui
    KF6::KIOGui
)
