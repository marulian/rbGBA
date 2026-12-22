set(SDL_VERSION "3" CACHE STRING "Version of SDL to use (1.2, 2, or 3)")

if (SDL_VERSION EQUAL "3")
	find_package(SDL3)

	if (SDL3_FOUND)
		get_target_property(SDL3_INCLUDE_DIR SDL3::Headers INTERFACE_INCLUDE_DIRECTORIES)
		set(SDL_INCLUDE_DIR "${SDL3_INCLUDE_DIR}/SDL3")
		set(SDL_LIBRARY SDL3::SDL3)
		set(SDL_VERSION_DEBIAN "3-0")
		set(SDL_FOUND ON PARENT_SCOPE)
	else()
		set(SDL_VERSION "2")
	endif()
endif()

if (SDL_VERSION EQUAL "2")
	if (TARGET SDL2::SDL2)
		set(SDL2_FOUND ON)
		set(SDL2_LIBRARIES SDL2::SDL2)
		get_target_property(SDL2_INCLUDE_DIRS SDL2::SDL2 INTERFACE_INCLUDE_DIRECTORIES)
		if (NOT SDL2_INCLUDE_DIRS)
			set(SDL2_INCLUDE_DIRS "")
		endif()
		if (TARGET SDL2::SDL2main)
			set(SDL2MAIN_LIBRARY SDL2::SDL2main)
		endif()
	else()
		find_package(SDL2)
		if (NOT SDL2_FOUND)
			include(FindPkgConfig)
			pkg_search_module(SDL2 sdl2)
		endif()
	endif()

	if (SDL2_FOUND)
		set(SDL_INCLUDE_DIR ${SDL2_INCLUDE_DIRS})
		set(SDL_LIBRARY ${SDL2_LIBRARIES})
		link_directories(${SDL2_LIBDIR})
		set(SDL_VERSION_DEBIAN "2-2.0-0")
		set(SDL_FOUND ON PARENT_SCOPE)

		if (NOT SDL2MAIN_LIBRARY)
			if(TARGET SDL2::SDL2main)
				set(SDL2MAIN_LIBRARY SDL2::SDL2main)
			else()
				set(SDL2MAIN_LIBRARY "")
			endif()
		endif()

		if(APPLE)
			set(CMAKE_OSX_DEPLOYMENT_TARGET "10.7")
		endif()
		set(SDLMAIN_LIBRARY ${SDL2MAIN_LIBRARY})
	else()
		set(SDL_VERSION "1.2")
	endif()
endif()

if(SDL_VERSION EQUAL "1.2")
	find_package(SDL 1.2)
	if(SDL_FOUND)
		set(SDL_VERSION "1.2")
		set(SDL_VERSION_DEBIAN "1.2debian")
		set(USE_PIXMAN ON)
	endif()
endif()

if (NOT SDL3_FOUND AND NOT SDL2_FOUND AND NOT SDL_FOUND)
	set(SDL_FOUND OFF PARENT_SCOPE)
	set(BUILD_SDL OFF PARENT_SCOPE)
	return()
endif()

set(SDL_VERSION "${SDL_VERSION}" PARENT_SCOPE)
add_definitions(-DBUILD_SDL)

find_feature(USE_PIXMAN "pixman-1")
if(USE_PIXMAN)
	add_definitions(-DUSE_PIXMAN)
	set(CPACK_DEBIAN_PACKAGE_DEPENDS "${CPACK_DEBIAN_PACKAGE_DEPENDS},libpixman-1.0" PARENT_SCOPE)
endif()

if(WIN32)
	list(APPEND SDL_LIBRARY imm32 setupapi version winmm)
elseif(APPLE)
	list(APPEND SDL_LIBRARY "-framework AppKit" "-framework AudioUnit" "-framework Carbon" "-framework CoreAudio" "-framework AudioToolbox" "-framework ForceFeedback" "-framework IOKit")
	if(NOT CMAKE_SYSTEM_VERSION VERSION_LESS "17.0") # Darwin 17.x is macOS 10.13
		list(APPEND SDL_LIBRARY "-framework Metal")
	endif()
	if(NOT CMAKE_SYSTEM_VERSION VERSION_LESS "19.0") # Darwin 19.x is macOS 10.15
		list(APPEND SDL_LIBRARY "-framework GameController" "-framework CoreHaptics")
	endif()
endif()

if(NOT SDLMAIN_LIBRARY)
	set(SDLMAIN_LIBRARY "")
endif()

set(CPACK_DEBIAN_PACKAGE_DEPENDS "${CPACK_DEBIAN_PACKAGE_DEPENDS},libsdl${SDL_VERSION_DEBIAN}" PARENT_SCOPE)

file(GLOB PLATFORM_SRC ${CMAKE_CURRENT_SOURCE_DIR}/sdl-*.c)
set(PLATFORM_LIBRARY ${SDL_LIBRARY} ${SDLMAIN_LIBRARY} ${SDL_LIBRARY} ${PIXMAN-1_LIBRARIES})
include_directories(${CMAKE_CURRENT_SOURCE_DIR} ${PIXMAN-1_INCLUDE_DIRS} ${SDL_INCLUDE_DIR})

set(SDL_INCLUDE_DIR "${SDL_INCLUDE_DIR}" PARENT_SCOPE)
set(SDL_LIBRARY "${SDL_LIBRARY}" PARENT_SCOPE)
set(SDLMAIN_LIBRARY "${SDLMAIN_LIBRARY}" PARENT_SCOPE)

set(MAIN_SRC
	${CMAKE_CURRENT_SOURCE_DIR}/main.c
	${CMAKE_CURRENT_SOURCE_DIR}/rbgba-core-helpers.c)
set(RBGBA_UI_ENABLED OFF)
set(RBGBA_UI_USE_GLES OFF)

if((BUILD_GL OR BUILD_GLES2 OR BUILD_GLES3) AND SDL_VERSION EQUAL "2")
	set(RBGBA_UI_ENABLED ON)
	set(IMGUI_DIR ${PROJECT_SOURCE_DIR}/src/third-party/imgui)
	list(APPEND MAIN_SRC
		${CMAKE_CURRENT_SOURCE_DIR}/rbgba-ui.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/rbgba-input.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-config.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-session.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-savestates.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-emulation.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-av.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-tools.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-settings.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-dialogs.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-menubar.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-launcher.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-controls.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-gameview.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/ui/ui-shaders.cpp
		${IMGUI_DIR}/imgui.cpp
		${IMGUI_DIR}/imgui_draw.cpp
		${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
		${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
	if(NOT (BUILD_GL AND NOT ANDROID))
		set(RBGBA_UI_USE_GLES ON)
	endif()
	if(WIN32)
		list(APPEND SDL_LIBRARY comdlg32 ole32 shell32 uuid)
	endif()
endif()

if(BUILD_GL)
	list(APPEND MAIN_SRC ${CMAKE_CURRENT_SOURCE_DIR}/gl-sdl.c)
endif()
if(BUILD_GLES2)
	list(APPEND MAIN_SRC ${CMAKE_CURRENT_SOURCE_DIR}/gles2-sdl.c)
	include_directories(${OPENGLES2_INCLUDE_DIR})
endif()
if(BUILD_GL OR BUILD_GLES2)
	list(APPEND PLATFORM_SRC ${CMAKE_CURRENT_SOURCE_DIR}/gl-common.c)
endif()
if(SDL_VERSION VERSION_LESS "2")
	list(APPEND MAIN_SRC ${CMAKE_CURRENT_SOURCE_DIR}/sw-sdl1.c)
else()
	list(APPEND MAIN_SRC ${CMAKE_CURRENT_SOURCE_DIR}/sw-sdl2.c)
endif()

if(ENABLE_SCRIPTING)
	if(BUILD_PYTHON)
		list(APPEND PLATFORM_LIBRARY ${BINARY_NAME}-pylib)
	endif()
endif()

if(ANDROID)
	add_library(${BINARY_NAME}-sdl SHARED ${PLATFORM_SRC} ${MAIN_SRC})
else()
	add_executable(${BINARY_NAME}-sdl WIN32 ${PLATFORM_SRC} ${MAIN_SRC})
endif()
set(SDL_UI_DEFINES "${FEATURE_DEFINES};${FUNCTION_DEFINES};${OS_DEFINES}")
if(RBGBA_UI_ENABLED)
	list(APPEND SDL_UI_DEFINES ENABLE_RBGBA_UI)
	if(RBGBA_UI_USE_GLES)
		list(APPEND SDL_UI_DEFINES RBGBA_UI_USE_GLES IMGUI_IMPL_OPENGL_ES2)
	endif()
	target_include_directories(${BINARY_NAME}-sdl PRIVATE ${PROJECT_SOURCE_DIR}/src/third-party/imgui ${PROJECT_SOURCE_DIR}/src/third-party/imgui/backends)
	set_target_properties(${BINARY_NAME}-sdl PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON)
endif()
if(ANDROID)
	set_target_properties(${BINARY_NAME}-sdl PROPERTIES COMPILE_DEFINITIONS "${SDL_UI_DEFINES}" OUTPUT_NAME "main")
	target_link_libraries(${BINARY_NAME}-sdl ${BINARY_NAME} ${PLATFORM_LIBRARY} ${OPENGL_LIBRARY} ${OPENGLES2_LIBRARY} log android GLESv2)
else()
	set_target_properties(${BINARY_NAME}-sdl PROPERTIES COMPILE_DEFINITIONS "${SDL_UI_DEFINES}" OUTPUT_NAME "rbGBA")
	target_link_libraries(${BINARY_NAME}-sdl ${BINARY_NAME} ${PLATFORM_LIBRARY} ${OPENGL_LIBRARY} ${OPENGLES2_LIBRARY})
endif()
if(WIN32)
	set_target_properties(${BINARY_NAME}-sdl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	add_custom_target(rbGBA DEPENDS ${BINARY_NAME}-sdl)
endif()
install(TARGETS ${BINARY_NAME}-sdl DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT ${BINARY_NAME}-sdl)
if(UNIX AND NOT ANDROID)
	install(FILES ${PROJECT_SOURCE_DIR}/doc/mgba.6 DESTINATION ${MANDIR}/man6 COMPONENT ${BINARY_NAME}-sdl)
	install(DIRECTORY ${PROJECT_SOURCE_DIR}/res/shaders DESTINATION ${CMAKE_INSTALL_DATADIR}/rbGBA COMPONENT ${BINARY_NAME}-sdl)
endif()

debug_strip(${BINARY_NAME}-sdl)
