# Nativ3DS: the recompiled USA HOME Menu and Instruction Manual applet on the plain Clockwork runtime
# each a module (DLL) of one window. Windows only, with the portable LLVM-MinGW tools.
if(NOT MINGW)
    message(FATAL_ERROR "Nativ3DS is built with the portable LLVM-MinGW tools (home_menu/build.ps1)")
endif()
# Installed (home_menu/installer, kit.txt): the runtime comes compiled, and only the console's programs are built
if(EXISTS "${CMAKE_SOURCE_DIR}/kit.txt")
    set(HOME_KIT ON)
    set(HOME_RUNTIME "${CMAKE_SOURCE_DIR}/runtime")
    file(GLOB HOME_OBJECTS "${CMAKE_SOURCE_DIR}/runtime/objects/*.obj")
    add_library(home_enet INTERFACE)
    target_include_directories(home_enet INTERFACE third_party/enet/include)
    target_link_libraries(home_enet INTERFACE ws2_32 winmm)
    add_library(home_runtime INTERFACE)
    target_link_libraries(home_runtime INTERFACE ${HOME_OBJECTS})
    set(HOME_MODULE_CODE)
else()
set(HOME_MODULE_CODE module.cpp)
set(HOME_RUNTIME "${CMAKE_CURRENT_BINARY_DIR}/runtime")
# ENet (MIT, third_party/enet): the local wireless rooms of Citra/Azahar (room_protocol.h)
add_library(home_enet STATIC third_party/enet/callbacks.c third_party/enet/compress.c third_party/enet/host.c
    third_party/enet/list.c third_party/enet/packet.c third_party/enet/peer.c third_party/enet/protocol.c
    third_party/enet/win32.c)
target_include_directories(home_enet PUBLIC third_party/enet/include)
target_compile_options(home_enet PRIVATE -w)
target_link_libraries(home_enet PUBLIC ws2_32 winmm)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS prepare_runtime.py pica_effects.py pica_gas.py more_services.py tall_screen.py fast_shaders.py vertex_batches.py runtime_files/shader_batch.h)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/prepare_runtime.py"
            "${UPSTREAM}/clockwork-master/runtime" "${HOME_RUNTIME}"
    COMMAND_ERROR_IS_FATAL ANY
)

set(HOME_RUNTIME_FILES
    arm_ops.c audio/bcstm.cpp audio/dsp_hle.cpp
    dump.cpp frontend/sdl.cpp frontend/settings.cpp
    hle/apt.cpp hle/cecd.cpp hle/cfg.cpp hle/dsp.cpp hle/err.cpp hle/frd.cpp hle/fs.cpp
    hle/gsp.cpp hle/hid.cpp hle/offline.cpp hle/ptm.cpp hle/service.cpp hle/srv.cpp
    hle/stubs.cpp hle/uds.cpp hle/y2r.cpp
    kernel/kernel.cpp kernel/svc.cpp
    level5.cpp loader.cpp log.cpp memory.cpp mods.cpp net/air.cpp net/relay.cpp platform.cpp
    video/gpu/gpu.cpp video/lighting.cpp video/pica.cpp video/raster.cpp video/shader.cpp
    video/texture.cpp video/transfer.cpp video/upscale.cpp video/widescreen.cpp
)
list(TRANSFORM HOME_RUNTIME_FILES PREPEND "${HOME_RUNTIME}/src/")
# the runtime, the same in every module (each has its own copy of its state)
add_library(home_runtime OBJECT luma.cpp cheats.cpp hbldr.cpp interpreter.cpp plugins.cpp titles.cpp dlc.cpp wireless_reboot.cpp net.cpp http.cpp cia_install.cpp lcd.cpp ir_rst.cpp system_services.cpp cecd.cpp streetpass.cpp news.cpp boss.cpp motion.cpp ldr_ro.cpp act.cpp act_server.cpp shop_account.cpp console_model.cpp amiibo.cpp nfc.cpp lcd_readback.cpp camera.cpp keyboard.cpp mii.cpp csnd.cpp
    friends_link.cpp friends_service.cpp local_play.cpp download_play.cpp room_client.cpp apt_wrap.cpp tls_bridge.cpp ssl.cpp nim_u.cpp
    ../src/host.cpp ../src/sdl_track.cpp ../src/shared_font.cpp ../src/microphone.cpp ${HOME_RUNTIME_FILES})
set(HOME_INCLUDES "${HOME_RUNTIME}/include" "${HOME_RUNTIME}/src" "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/src")
set(HOME_FORCE_INCLUDE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${CMAKE_SOURCE_DIR}/src/sdl_track.h\">")
target_include_directories(home_runtime PRIVATE ${HOME_INCLUDES})
target_compile_options(home_runtime PRIVATE ${HOME_FORCE_INCLUDE})
# as the recompiled code it stands in for (home_module below)
set_source_files_properties(interpreter.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-fwrapv;-O2")
target_link_libraries(home_runtime PRIVATE SDL3::SDL3 home_enet)
endif()
set(HOME_INCLUDES "${HOME_RUNTIME}/include" "${HOME_RUNTIME}/src" "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/src")
set(HOME_FORCE_INCLUDE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${CMAKE_SOURCE_DIR}/src/sdl_track.h\">")

option(HOME_TRACE_CALLS "Recompiled code keeps a ring of recent calls per thread (slower; for crash reports)" OFF)
option(HOME_NATIVE_CPU "Installed titles' code built for this PC's processor (-march=native)" ON)

# a module: its recompiled code (generated/<name>), module.cpp and the program's own files
function(home_module target name)
    set(generated "${CMAKE_SOURCE_DIR}/generated/${name}")
    file(GLOB code CONFIGURE_DEPENDS "${generated}/*.c" "${generated}/*.cpp") # exceptions.cpp: home_menu/exceptions.py
    if(NOT code)
        message(FATAL_ERROR "Recompile ${name} first (home_menu/build.ps1)")
    endif()
    add_library(${target}_code OBJECT ${code})
    target_include_directories(${target}_code PRIVATE "${HOME_RUNTIME}/include" "${generated}")
    # RECOMP_ENTER: only the stop check (inline), or the ring of recent calls for crash reports
    target_compile_definitions(${target}_code PRIVATE $<IF:$<BOOL:${HOME_TRACE_CALLS}>,RECOMP_TRACE_CALLS,RECOMP_STOP_CHECK>)
    target_compile_options(${target}_code PRIVATE -ffp-contract=off -fwrapv -w
        $<IF:$<BOOL:${HOME_FAST_BUILD}>,-O0,-O2>)
    add_library(${target} SHARED ${HOME_MODULE_CODE} ${ARGN})
    set_target_properties(${target} PROPERTIES PREFIX "")
    target_include_directories(${target} PRIVATE ${HOME_INCLUDES})
    target_compile_options(${target} PRIVATE ${HOME_FORCE_INCLUDE})
    target_link_libraries(${target} PRIVATE home_runtime ${target}_code home_enet SDL3::SDL3 ws2_32 bcrypt winhttp crypt32 secur32 advapi32 user32)
    target_compile_definitions(${target} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS
        WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000002)
    target_link_options(${target} PRIVATE -static)
endfunction()
if(NOT HOME_KIT OR IS_DIRECTORY "${CMAKE_SOURCE_DIR}/generated/home-menu")
    home_module(HomeMenuCore home-menu menu_program.cpp apt.cpp services.cpp launch.cpp title_dialog.cpp panel_button.cpp)
endif()
if(NOT HOME_KIT OR IS_DIRECTORY "${CMAKE_SOURCE_DIR}/generated/manual-applet")
    home_module(ManualApplet manual-applet manual_program.cpp)
endif()
# The HOME Menu's other system applets (home_menu/build.ps1 recompiles the ones dumped in
# system_dumps/applets): applets/<title id>.dll, the same program as the manual's
set(HOME_APPLETS
    "0004003000009302:0x113:Game Notes applet"
    "0004003000009602:0x112:Friend List applet"
    "0004003000009702:0x116:Notifications applet"
    "000400300000bd02:0x117:Miiverse applet"
    "0004003000009002:0x110:Camera applet"
    "0004003000009402:0x114:Internet Browser applet"
    # library applets, which run over the program that starts them
    "000400300000c802:0x401:Software keyboard applet"
    "000400300000c502:0x406:Error display applet"
    "000400300000c902:0x402:Mii selector applet"
    "000400300000cb02:0x404:Photo selector applet"
    "000400300000cc02:0x405:Sound selector applet"
    "000400300000ce02:0x407:eShop applet"
    "000400300000cd02:0x408:Circle Pad Pro calibration applet"
    "000400300000f602:0x409:Notepad applet"
    "0004003000008b02:0x118:Miiverse posting applet"
    "0004003000009e02:0x119:amiibo settings applet")
set(HOME_APPLET_TARGETS)
foreach(entry ${HOME_APPLETS})
    string(REPLACE ":" ";" parts "${entry}")
    list(GET parts 0 tid)
    list(GET parts 1 app)
    list(GET parts 2 what)
    if(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/generated/applets/${tid}")
        home_module(applet_${tid} applets/${tid} manual_program.cpp coroutines.cpp)
        target_compile_definitions(applet_${tid} PRIVATE APPLET_TITLE=0x${tid}ULL APPLET_APP=${app}
            "APPLET_NAME=\"${what}\"")
        set_target_properties(applet_${tid} PROPERTIES OUTPUT_NAME ${tid})
        list(APPEND HOME_APPLET_TARGETS applet_${tid})
    endif()
endforeach()
# Installed titles (home_menu/install_title.ps1), one module each: titles/<title id>.dll, built only
# when asked for (target title_<title id>)
file(GLOB HOME_TITLES LIST_DIRECTORIES true CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/generated/titles/*")
foreach(dir ${HOME_TITLES})
    if(IS_DIRECTORY "${dir}")
        get_filename_component(tid "${dir}" NAME)
        home_module(title_${tid} titles/${tid} title_program.cpp coroutines.cpp)
        target_compile_definitions(title_${tid} PRIVATE TITLE_ID=0x${tid}ULL)
        if(tid STREQUAL "0004001000021000") # the port's options inside Settings (settings_port.py)
            target_sources(title_${tid} PRIVATE settings_port.cpp)
        endif()
        # a title is built on the PC that installs it (native_build.h): for its own processor
        # a plugin changes the game's functions one by one (plugins.cpp): each stays by itself
        file(GLOB plugin_code CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/generated/titles/${tid}/cro_plugin_*.c")
        if(plugin_code)
            target_compile_options(title_${tid}_code PRIVATE -fno-inline-functions)
        endif()
        if(HOME_NATIVE_CPU)
            target_compile_options(title_${tid}_code PRIVATE -march=native)
        endif()
        set_target_properties(title_${tid} PROPERTIES OUTPUT_NAME ${tid} EXCLUDE_FROM_ALL TRUE)
        set_target_properties(title_${tid}_code PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
endforeach()

if(HOME_KIT)
    return() # the window and what goes with it came compiled
endif()

# the online friends client, one per process: the modules reach it through friends_link.cpp
add_library(HomeFriends SHARED friends.cpp)
set_target_properties(HomeFriends PROPERTIES PREFIX "")
target_include_directories(HomeFriends PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(HomeFriends PRIVATE SDL3::SDL3 ws2_32 bcrypt winhttp crypt32 advapi32)

# the window and whatever module runs in it
enable_language(RC)
add_executable(Nativ3DS host_main.cpp rosalina_tools.cpp room_server.cpp amiibo.cpp phone_screen.cpp Nativ3DS.rc)
target_include_directories(Nativ3DS PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(Nativ3DS PRIVATE SDL3::SDL3 psapi windowscodecs ole32 oleaut32 bcrypt gdi32 ws2_32 iphlpapi home_enet)
add_dependencies(Nativ3DS HomeMenuCore ManualApplet HomeFriends InstallCia)

# InstallCia.exe: installs a .cia in nand/title without Python (cia_installer.h; FBI and download play)
add_executable(InstallCia install_cia_main.cpp)
target_compile_options(InstallCia PRIVATE -municode)
target_link_options(InstallCia PRIVATE -municode -static)
target_link_libraries(InstallCia PRIVATE bcrypt)
target_compile_definitions(InstallCia PRIVATE _WIN32_WINNT=0x0A00 NOMINMAX _CRT_SECURE_NO_WARNINGS)

foreach(target home_runtime Nativ3DS HomeFriends)
    target_compile_definitions(${target} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS
        WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000002)
    target_link_options(${target} PRIVATE -static)
endforeach()
target_link_options(Nativ3DS PRIVATE -municode -mwindows) # no black window: the log goes to log.txt (log_file.h)
add_custom_command(TARGET Nativ3DS POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE_DIR:Nativ3DS>")
