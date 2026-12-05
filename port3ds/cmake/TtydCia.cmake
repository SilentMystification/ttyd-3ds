# ttyd_add_cia(<target>
#     TITLE <text> [NAME <text>] SUBTITLE <text> UNIQUE_ID <0x...> PRODUCT_CODE <KTR-N-XXXX>
#     [VERSION_MAJOR <n> VERSION_MINOR <n> VERSION_MICRO <n> VERSION_TEXT <x.y.z>]
#     [BUILD_HEADER <port3ds_build.h>] [SHORT_DESC <text>] [AUTHOR <text>] [ICON <png 48x48>] [BANNER <png 256x128>] [DEV])
#
# DEV with BUILD_HEADER: the CIA title version is VERSION_MAJOR.(n>>4 & 63).(n & 15) for the build number n in
# BUILD_HEADER (PORT3DS_BUILD_STRING "#n ..."), read at build time (cmake/MakeromDev.cmake); it wraps at n % 1024.
#
# TITLE is the short name the rsf takes (makerom limits it to 8 characters).
# NAME is the HOME Menu title (SMDH short title), the banner/icon text and
# the default long description; it defaults to TITLE. DEV appends " DEV" to
# NAME and paints a DEV band on the generated icon and banner.
#
# Builds <target>.3dsx and <target>.cia next to the ELF of executable
# <target>. The banner, icon and banner sound are generated placeholder art
# (tools/port3ds/make_placeholder_art.py); no game data is involved. ICON and
# BANNER replace the generated icon and banner (the banner sound stays).
# The CIA uses port3ds/rsf/ttyd.rsf.

option(TTYD_CIA "Build the CIA (makerom compresses the code: ~70-100 s); OFF builds the 3dsx only" ON)
option(TTYD_CIA_DETERMINISTIC "Rewrite the CIA's random ticket/TMD fields for byte-identical builds (console install untested)" OFF)
# LOCAL-ONLY art from the owner's own disc (tools/port3ds/make_disc_art.py): the icon is the Mario medallion of the
# chapter card, the banner the title logo. The output stays under the build directory and must not be shared:
# release and shared builds keep this OFF (the CIA/3dsx hold no game assets).
option(TTYD_DISC_ART "LOCAL ONLY: make the icon and banner from the US disc (never for release or shared builds)" OFF)
set(TTYD_DISC_ART_SRC "" CACHE PATH "Disc image (or its directory) for TTYD_DISC_ART; default: iso/ of the repo")
set(TTYD_DISC_ART_DIR "" CACHE PATH "Directory with icon[_dev].png and banner[_dev].png already made by make_disc_art.py --both (tools/port3ds/build.sh makes it on the host, because the Docker build cannot see the disc)")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(MAKEROM makerom)
find_program(BANNERTOOL bannertool)
find_program(SMDHTOOL smdhtool HINTS "$ENV{DEVKITPRO}/tools/bin" REQUIRED)
find_program(TOOL_3DSXTOOL 3dsxtool HINTS "$ENV{DEVKITPRO}/tools/bin" REQUIRED)
if(NOT MAKEROM OR NOT BANNERTOOL)
    message(STATUS "makerom or bannertool not found: building the 3dsx only (the Docker build makes the CIA)")
endif()

set(TTYD_PORT3DS_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
get_filename_component(TTYD_PORT3DS_DIR "${TTYD_PORT3DS_DIR}" ABSOLUTE)
get_filename_component(TTYD_REPO_DIR "${TTYD_PORT3DS_DIR}/.." ABSOLUTE)

function(ttyd_add_cia target)
    cmake_parse_arguments(ARG "DEV" "TITLE;NAME;SUBTITLE;UNIQUE_ID;PRODUCT_CODE;SHORT_DESC;AUTHOR;VERSION_MAJOR;VERSION_MINOR;VERSION_MICRO;VERSION_TEXT;ICON;BANNER;BUILD_HEADER" "" ${ARGN})
    foreach(req TITLE UNIQUE_ID PRODUCT_CODE)
        if(NOT ARG_${req})
            message(FATAL_ERROR "ttyd_add_cia(${target}): ${req} is required")
        endif()
    endforeach()
    if(NOT ARG_NAME)
        set(ARG_NAME "${ARG_TITLE}")
    endif()
    set(dev_art)
    if(ARG_DEV)
        # Owner 2026-12-06: the HOME Menu title is the plain game name, also in dev CIAs.
        set(dev_art --dev)
    endif()
    if(NOT ARG_SHORT_DESC)
        set(ARG_SHORT_DESC "${ARG_NAME}")
    endif()
    # The CIA title version (makerom -major/-minor/-micro) and the version in
    # the SMDH description (the SMDH has no version field).
    set(version_args)
    if(DEFINED ARG_VERSION_MAJOR)
        set(version_args -major ${ARG_VERSION_MAJOR} -minor ${ARG_VERSION_MINOR} -micro ${ARG_VERSION_MICRO})
    endif()
    if(ARG_VERSION_TEXT)
        set(ARG_SHORT_DESC "${ARG_SHORT_DESC} v${ARG_VERSION_TEXT}")
    endif()
    if(NOT ARG_AUTHOR)
        set(ARG_AUTHOR "ttyd-3ds")
    endif()

    set(art "${CMAKE_CURRENT_BINARY_DIR}/${target}_art")
    set(rsf "${TTYD_PORT3DS_DIR}/rsf/ttyd.rsf")
    if(NOT TTYD_RETAIL)
        # Dev builds also get ns:s (the devupdate "reboot" command: NS_RebootToTitle, unattended recovery from a
        # dead GPU). The retail rsf stays as it is. 31 services + ns:s = 32 (the limit is 34).
        file(READ "${rsf}" rsf_text)
        string(REPLACE "   - nfc:u\n" "   - nfc:u\n   - ns:s\n" rsf_text "${rsf_text}")
        set(rsf "${CMAKE_CURRENT_BINARY_DIR}/${target}_dev.rsf")
        file(WRITE "${rsf}" "${rsf_text}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TTYD_PORT3DS_DIR}/rsf/ttyd.rsf")
    endif()
    set(gen "${TTYD_REPO_DIR}/tools/port3ds/make_placeholder_art.py")
    set(icon_png "${art}/icon.png")
    if(ARG_ICON)
        set(icon_png "${ARG_ICON}")
    endif()
    set(banner_png "${art}/banner.png")
    if(ARG_BANNER)
        set(banner_png "${ARG_BANNER}")
    endif()

    set(disc_art_deps)
    if(TTYD_DISC_ART AND NOT ARG_ICON AND NOT ARG_BANNER)
        # Owner 2026-12-06: the disc-art icon carries no "DEV" mark (also in dev CIAs); the banner keeps the DEV band.
        set(disc_sfx "")
        set(banner_sfx "")
        if(ARG_DEV)
            set(banner_sfx "_dev")
        endif()
        if(TTYD_DISC_ART_DIR)
            foreach(f icon${disc_sfx} banner${banner_sfx})
                if(NOT EXISTS "${TTYD_DISC_ART_DIR}/${f}.png")
                    message(FATAL_ERROR "TTYD_DISC_ART: ${TTYD_DISC_ART_DIR}/${f}.png is missing (run tools/port3ds/make_disc_art.py --both --out-dir DIR)")
                endif()
            endforeach()
            set(icon_png "${TTYD_DISC_ART_DIR}/icon${disc_sfx}.png")
            set(banner_png "${TTYD_DISC_ART_DIR}/banner${banner_sfx}.png")
        else()
            set(disc_src_args)
            if(TTYD_DISC_ART_SRC)
                set(disc_src_args --src "${TTYD_DISC_ART_SRC}")
            endif()
            set(disc_gen "${TTYD_REPO_DIR}/tools/port3ds/make_disc_art.py")
            execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${disc_gen}" --check ${disc_src_args}
                RESULT_VARIABLE disc_rc OUTPUT_VARIABLE disc_out ERROR_VARIABLE disc_err)
            if(NOT disc_rc EQUAL 0)
                message(FATAL_ERROR "TTYD_DISC_ART=ON needs the owner's US disc: ${disc_err}Set -DTTYD_DISC_ART_SRC=<disc .iso or its directory>, or turn TTYD_DISC_ART off.")
            endif()
            set(disc_dir "${art}/disc")
            add_custom_command(
                OUTPUT "${disc_dir}/icon${disc_sfx}.png" "${disc_dir}/banner${banner_sfx}.png"
                COMMAND "${Python3_EXECUTABLE}" -I "${disc_gen}" --both ${disc_src_args} --out-dir "${disc_dir}"
                DEPENDS "${disc_gen}"
                VERBATIM
                COMMENT "Making the local icon and banner from the disc for ${target}")
            set(icon_png "${disc_dir}/icon${disc_sfx}.png")
            set(banner_png "${disc_dir}/banner${banner_sfx}.png")
        endif()
        message(STATUS "TTYD_DISC_ART: ${target} icon and banner come from the disc (LOCAL ONLY, do not share this build)")
    endif()

    add_custom_command(
        OUTPUT "${art}/banner.png" "${art}/icon.png" "${art}/banner.wav"
        COMMAND "${Python3_EXECUTABLE}" -I "${gen}" --title "${ARG_NAME}" --subtitle "${ARG_SUBTITLE}" --out-dir "${art}" ${dev_art}
        DEPENDS "${gen}"
        VERBATIM
        COMMENT "Generating placeholder art for ${target}")

    add_custom_command(
        OUTPUT "${art}/icon.smdh"
        COMMAND "${SMDHTOOL}" --create "${ARG_NAME}" "${ARG_SHORT_DESC}" "${ARG_AUTHOR}" "${icon_png}" "${art}/icon.smdh"
        DEPENDS "${icon_png}"
        VERBATIM
        COMMENT "Building SMDH for ${target}")

    set(out_dir "${CMAKE_CURRENT_BINARY_DIR}")
    add_custom_command(
        OUTPUT "${out_dir}/${target}.3dsx"
        COMMAND "${TOOL_3DSXTOOL}" "$<TARGET_FILE:${target}>" "${out_dir}/${target}.3dsx" "--smdh=${art}/icon.smdh"
        DEPENDS ${target} "${art}/icon.smdh"
        VERBATIM
        COMMENT "Building ${target}.3dsx")

    if(NOT TTYD_CIA OR NOT MAKEROM OR NOT BANNERTOOL)
        add_custom_target(${target}_package ALL DEPENDS "${out_dir}/${target}.3dsx")
        return()
    endif()

    add_custom_command(
        OUTPUT "${art}/banner.bnr"
        COMMAND "${BANNERTOOL}" makebanner -i "${banner_png}" -a "${art}/banner.wav" -o "${art}/banner.bnr"
        DEPENDS "${banner_png}" "${art}/banner.wav"
        VERBATIM
        COMMENT "Building banner for ${target}")

    # makerom randomises the ticket title key, ticket ID and TMD content ID: pin them (reproducible CIA) when enabled.
    set(determinize)
    if(TTYD_CIA_DETERMINISTIC)
        set(determinize COMMAND "${Python3_EXECUTABLE}" -I "${TTYD_REPO_DIR}/tools/port3ds/cia_deterministic.py" "${out_dir}/${target}.cia")
    endif()

    # DEV CIAs: the title version comes from the build number at build time (cmake/MakeromDev.cmake), so the HOME Menu
    # refreshes its cached icon and banner after an install. Release CIAs keep the fixed version.
    if(ARG_DEV AND ARG_BUILD_HEADER AND DEFINED ARG_VERSION_MAJOR)
        set(makerom_cmd "${CMAKE_COMMAND}" "-DMAKEROM=${MAKEROM}" "-DBUILD_HEADER=${ARG_BUILD_HEADER}"
            "-DVERSION_MAJOR=${ARG_VERSION_MAJOR}" -P "${TTYD_PORT3DS_DIR}/cmake/MakeromDev.cmake" --)
        set(version_args)
    else()
        set(makerom_cmd "${MAKEROM}")
    endif()

    add_custom_command(
        OUTPUT "${out_dir}/${target}.cia"
        COMMAND ${makerom_cmd} -f cia -o "${out_dir}/${target}.cia" -target t -exefslogo
                -elf "$<TARGET_FILE:${target}>" -rsf "${rsf}"
                ${version_args}
                -icon "${art}/icon.smdh" -banner "${art}/banner.bnr"
                "-DAPP_TITLE=${ARG_TITLE}" "-DAPP_PRODUCT_CODE=${ARG_PRODUCT_CODE}"
                "-DAPP_UNIQUE_ID=${ARG_UNIQUE_ID}"
        ${determinize}
        DEPENDS ${target} "${rsf}" "${art}/icon.smdh" "${art}/banner.bnr"
                "${TTYD_REPO_DIR}/tools/port3ds/cia_deterministic.py" "${TTYD_PORT3DS_DIR}/cmake/MakeromDev.cmake"
        VERBATIM
        COMMENT "Building ${target}.cia")

    add_custom_target(${target}_package ALL
        DEPENDS "${out_dir}/${target}.3dsx" "${out_dir}/${target}.cia")
endfunction()
