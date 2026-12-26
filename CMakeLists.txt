cmake_minimum_required(VERSION 3.21)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
project(zFastSaveLoad CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(GENERATE_UNION_API_LIB ON CACHE BOOL "" FORCE)
# one build for each engine: -DENGINE=G2A (Gothic II Night of the Raven, Archolos) or -DENGINE=G1 (Gothic I)
set(ENGINE G2A CACHE STRING "G2A or G1")
set(GOTHIC_API_${ENGINE} ON CACHE BOOL "" FORCE)
add_subdirectory(deps/union-api)
add_subdirectory(deps/gothic-api)

if(ENGINE STREQUAL "G1")
  add_library(zFastSaveLoad SHARED src/gothic1/Plugin.cpp src/gothic1/Optimizations.cpp src/gothic1/Sampler.cpp src/gothic1/SelfTest.cpp)
else()
  add_library(zFastSaveLoad SHARED src/Plugin.cpp src/Optimizations.cpp src/WorldOpts.cpp src/LoopOpts.cpp src/NpcOpts.cpp src/SaveOpts.cpp src/TextOpts.cpp src/KeepVobs.cpp src/ItemScripts.cpp src/ScriptHooks.cpp src/WorldCache.cpp src/BackgroundSave.cpp src/SaveNotice.cpp src/LoadNotice.cpp src/LoadCopy.cpp src/Stutter.cpp src/Heap.cpp src/Diag.cpp src/Fixes.cpp src/SelfTest.cpp src/Sampler.cpp)
endif()
target_link_libraries(zFastSaveLoad PRIVATE gothic_api union_api_lib)
target_compile_options(zFastSaveLoad PRIVATE /bigobj /W3 /wd4005 /wd4996 /utf-8 /Zi)
# /PDBALTPATH: no path of this PC in the DLL
target_link_options(zFastSaveLoad PRIVATE /DEBUG /PDBALTPATH:%_PDB% /MAP:zFastSaveLoad.map /OPT:REF /OPT:ICF)   # PDB for crash dumps, map for tools/crash.py
target_compile_definitions(zFastSaveLoad PRIVATE _CRT_SECURE_NO_WARNINGS)
