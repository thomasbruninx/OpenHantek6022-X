# SPDX-License-Identifier: GPL-2.0-or-later
#
# OpenHantekMcp: Model Context Protocol server library.
# Depends only on Qt (Core, Gui, Network) - not on the OpenHantek application classes -
# so it can be unit-tested against a synthetic instrument.

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network)

add_library(OpenHantekMcp STATIC
    instrument.cpp
    dsp.cpp
    schema.cpp
    capturestore.cpp
    waveformimage.cpp
    toolbox.cpp
    tools_capture.cpp
    tools_measure.cpp
    tools_diag.cpp
    tools_workflow.cpp
    server.cpp
    config.h instrument.h dsp.h schema.h capturestore.h waveformimage.h toolbox.h server.h
)
set_target_properties(OpenHantekMcp PROPERTIES AUTOMOC ON POSITION_INDEPENDENT_CODE ON)
target_include_directories(OpenHantekMcp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(OpenHantekMcp PUBLIC Qt6::Core Qt6::Gui Qt6::Network)
target_compile_features(OpenHantekMcp PUBLIC cxx_std_17)
