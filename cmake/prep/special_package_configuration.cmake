if(UNIX)
    if(${SUNSHINE_CONFIGURE_HOMEBREW})
        configure_file(packaging/sunshine.rb sunshine.rb @ONLY)
    endif()
endif()

if(APPLE)
    if(${SUNSHINE_CONFIGURE_PORTFILE})
        configure_file(packaging/macos/Portfile Portfile @ONLY)
    endif()
elseif(UNIX)
    # configure the .desktop file
    set(SUNSHINE_DESKTOP_ICON "${PROJECT_FQDN}")
    if(${SUNSHINE_BUILD_APPIMAGE})
        configure_file(packaging/linux/AppImage/${PROJECT_FQDN}.desktop ${PROJECT_FQDN}.desktop @ONLY)
    elseif(${SUNSHINE_BUILD_FLATPAK})
        configure_file(packaging/linux/flatpak/${PROJECT_FQDN}.desktop ${PROJECT_FQDN}.desktop @ONLY)
    else()
        configure_file(packaging/linux/${PROJECT_FQDN}.desktop ${PROJECT_FQDN}.desktop @ONLY)
        configure_file(packaging/linux/${PROJECT_FQDN}.terminal.desktop ${PROJECT_FQDN}.terminal.desktop @ONLY)
    endif()

    # configure metadata file
    configure_file(packaging/linux/${PROJECT_FQDN}.metainfo.xml ${PROJECT_FQDN}.metainfo.xml @ONLY)

    # User-scoped portable services retain their startup delay. Native machine
    # hosts are installed as separate system units and reconciled by the
    # session controller without participating in the desktop startup path.
    set(SUNSHINE_SERVICE_READINESS_COMMAND "ExecStartPre=/bin/sleep 5")

    # configure service
    configure_file(packaging/linux/app-${PROJECT_FQDN}.service.in app-${PROJECT_FQDN}.service @ONLY)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT SUNSHINE_BUILD_STEAMOS)
        # These files are executed/read by root. They intentionally do not
        # follow a user-selectable CMAKE_INSTALL_PREFIX.
        set(VIBESHINE_PRIVILEGED_LIBEXEC_INSTALL_DIR "/usr/libexec/vibeshine")
        set(VIBESHINE_DRM_SOURCE_INSTALL_DIR "/usr/src/vibeshine-drm-${PROJECT_VERSION_NUMERIC}")
        set(VIBESHINE_DS5_SOURCE_INSTALL_DIR "/usr/src/vibeshine-ds5-${PROJECT_VERSION_NUMERIC}")
        set(VIBESHINE_DS5_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third-party/libvirtualgamepad/linux/vibeshine-ds5")
        if(NOT EXISTS "${VIBESHINE_DS5_SOURCE_DIR}/Makefile")
            message(FATAL_ERROR "libvirtualgamepad Linux DualSense sources are unavailable")
        endif()
        configure_file(packaging/linux/vibeshine-ds5-install.in vibeshine-ds5-install @ONLY)
        configure_file("${VIBESHINE_DS5_SOURCE_DIR}/dkms.conf.in" vibeshine-ds5-dkms.conf @ONLY)
        set(VIBESHINE_SYSTEM_UNIT_INSTALL_DIR "/usr/lib/systemd/system")
        set(VIBESHINE_SYSUSERS_INSTALL_DIR "/usr/lib/sysusers.d")
        if(NOT LIBVIRTUALDISPLAY_LINUX_ROOT OR NOT EXISTS "${LIBVIRTUALDISPLAY_LINUX_ROOT}/vibeshine-drm/Makefile")
            message(FATAL_ERROR "libvirtualdisplay Linux assets are unavailable")
        endif()
        # Kernel fixes the pinned driver does not have yet go onto a build copy,
        # so the submodule stays clean and the source identity below covers them.
        set(VIBESHINE_DRM_PINNED_DIR "${LIBVIRTUALDISPLAY_LINUX_ROOT}/vibeshine-drm")
        set(VIBESHINE_DRM_SOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/vibeshine-drm-source")
        set(_vibebeam_drm_patch
                "${CMAKE_SOURCE_DIR}/packaging/linux/patches/vibeshine-drm/0001-linux-7.4-create-state.patch")
        # CONFIGURE_DEPENDS on the glob only notices files entering or leaving
        # it, not content changes to an existing driver source file.
        file(GLOB _vibebeam_drm_pinned CONFIGURE_DEPENDS "${VIBESHINE_DRM_PINNED_DIR}/*")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                ${_vibebeam_drm_pinned} "${_vibebeam_drm_patch}")
        file(REMOVE_RECURSE "${VIBESHINE_DRM_SOURCE_DIR}")
        file(COPY "${VIBESHINE_DRM_PINNED_DIR}/" DESTINATION "${VIBESHINE_DRM_SOURCE_DIR}")
        find_program(VIBEBEAM_PATCH_EXECUTABLE patch REQUIRED)
        execute_process(
                COMMAND "${VIBEBEAM_PATCH_EXECUTABLE}" -p3 --batch --forward --fuzz=0 -i "${_vibebeam_drm_patch}"
                WORKING_DIRECTORY "${VIBESHINE_DRM_SOURCE_DIR}"
                RESULT_VARIABLE _vibebeam_drm_patch_result)
        if(NOT _vibebeam_drm_patch_result EQUAL 0)
            message(FATAL_ERROR "The Linux 7.4 display driver patch no longer applies; update it or drop it if the pinned driver has the change")
        endif()
        file(GLOB VIBESHINE_DRM_HASH_INPUTS
                "${VIBESHINE_DRM_SOURCE_DIR}/*.c"
                "${VIBESHINE_DRM_SOURCE_DIR}/*.h")
        list(FILTER VIBESHINE_DRM_HASH_INPUTS EXCLUDE REGEX "\\.mod\\.c$")
        list(APPEND VIBESHINE_DRM_HASH_INPUTS
                "${VIBESHINE_DRM_SOURCE_DIR}/Makefile"
                "${VIBESHINE_DRM_SOURCE_DIR}/build-module"
                "${VIBESHINE_DRM_SOURCE_DIR}/dkms.conf.in")
        list(SORT VIBESHINE_DRM_HASH_INPUTS)
        # The source identity is embedded in the configured root installer.
        set(VIBESHINE_DRM_HASH_MATERIAL "")
        foreach(VIBESHINE_DRM_HASH_INPUT IN LISTS VIBESHINE_DRM_HASH_INPUTS)
            file(SHA256 "${VIBESHINE_DRM_HASH_INPUT}" VIBESHINE_DRM_INPUT_HASH)
            file(RELATIVE_PATH VIBESHINE_DRM_INPUT_NAME
                    "${VIBESHINE_DRM_SOURCE_DIR}"
                    "${VIBESHINE_DRM_HASH_INPUT}")
            string(APPEND VIBESHINE_DRM_HASH_MATERIAL
                    "${VIBESHINE_DRM_INPUT_NAME}:${VIBESHINE_DRM_INPUT_HASH}\n")
        endforeach()
        string(APPEND VIBESHINE_DRM_HASH_MATERIAL
                "package-version:${PROJECT_VERSION_NUMERIC}\n")
        string(SHA256 VIBESHINE_DRM_SOURCE_ID "${VIBESHINE_DRM_HASH_MATERIAL}")
        # Privileged services supplied by libvirtualdisplay build and provision
        # display outputs before the display manager enumerates DRM devices.
        configure_file("${LIBVIRTUALDISPLAY_LINUX_ROOT}/packaging/vibeshine-vkms.service.in" vibeshine-vkms.service @ONLY)
        configure_file("${LIBVIRTUALDISPLAY_LINUX_ROOT}/packaging/vibeshine-vkms-control.socket.in" vibeshine-vkms-control.socket @ONLY)
        configure_file("${LIBVIRTUALDISPLAY_LINUX_ROOT}/packaging/vibeshine-vkms-control@.service.in" vibeshine-vkms-control@.service @ONLY)
        configure_file("${LIBVIRTUALDISPLAY_LINUX_ROOT}/packaging/vibeshine-drm-setup.service.in" vibeshine-drm-setup.service @ONLY)
        configure_file("${LIBVIRTUALDISPLAY_LINUX_ROOT}/packaging/vibeshine-drm-install.in" vibeshine-drm-install @ONLY)
        # Vibebeam: during a package upgrade the DKMS hook removes the module files before this
        # script unloads the module, so "modprobe -r" reports "Module not found" even though
        # the old module is still loaded. Fall back to rmmod, which works from the loaded
        # module alone. Fail the build if the upstream text changes so this is revisited.
        file(READ "${CMAKE_CURRENT_BINARY_DIR}/vibeshine-drm-install" _vibebeam_drm_install)
        set(_vibebeam_unload_old [=[  if ! modprobe -r "$MODULE_NAME"; then]=])
        set(_vibebeam_unload_new [=[  if ! modprobe -r "$MODULE_NAME" 2>/dev/null && ! rmmod "$MODULE_NAME"; then]=])
        string(FIND "${_vibebeam_drm_install}" "${_vibebeam_unload_old}" _vibebeam_unload_at)
        if(_vibebeam_unload_at EQUAL -1)
            message(FATAL_ERROR "vibeshine-drm-install no longer contains the expected modprobe -r line; update the Vibebeam unload fix")
        endif()
        string(REPLACE "${_vibebeam_unload_old}" "${_vibebeam_unload_new}" _vibebeam_drm_install "${_vibebeam_drm_install}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/vibeshine-drm-install" "${_vibebeam_drm_install}")
        configure_file("${VIBESHINE_DRM_SOURCE_DIR}/dkms.conf.in" vibeshine-drm-dkms.conf @ONLY)
        file(READ "${CMAKE_SOURCE_DIR}/src_assets/linux/misc/postinst" VIBESHINE_BASE_POSTINST)
        configure_file(packaging/linux/vibeshine-preinst.in preinst @ONLY)
        configure_file(packaging/linux/vibepollo-postinst.in postinst @ONLY)
        configure_file(packaging/linux/vibepollo-prerm.in prerm @ONLY)
        configure_file(packaging/linux/vibeshine-postrm.in postrm @ONLY)
    endif()

    # configure kwin desktop permission file
    if (${SUNSHINE_ENABLE_KWIN})
        configure_file(packaging/linux/${PROJECT_FQDN}.kwin.desktop.in ${PROJECT_FQDN}.kwin.desktop @ONLY)
    endif()

    # configure the arch linux pkgbuild
    if(${SUNSHINE_CONFIGURE_PKGBUILD})
        # Arch forbids hyphens in pkgver. Removing the SemVer prerelease
        # separator also keeps e.g. 1.19.0beta.4 ordered below 1.19.0.
        set(SUNSHINE_ARCH_PKGVER "${PROJECT_VERSION_FULL}")
        string(REPLACE "-" "" SUNSHINE_ARCH_PKGVER "${SUNSHINE_ARCH_PKGVER}")
        string(REPLACE "+" "." SUNSHINE_ARCH_PKGVER "${SUNSHINE_ARCH_PKGVER}")
        configure_file(packaging/linux/Arch/PKGBUILD PKGBUILD @ONLY)
        configure_file(packaging/linux/Arch/vibepollo.install vibepollo.install @ONLY)
    endif()

    # configure the flatpak manifest
    if(${SUNSHINE_CONFIGURE_FLATPAK_MAN})
        configure_file(packaging/linux/flatpak/${PROJECT_FQDN}.yml ${PROJECT_FQDN}.yml @ONLY)
        file(COPY packaging/linux/flatpak/deps/ DESTINATION ${CMAKE_BINARY_DIR})
        file(COPY packaging/linux/flatpak/modules DESTINATION ${CMAKE_BINARY_DIR})
    endif()
endif()

# return if configure only is set
if(${SUNSHINE_CONFIGURE_ONLY})
    # message
    message(STATUS "SUNSHINE_CONFIGURE_ONLY: ON, exiting...")
    set(END_BUILD ON)
else()
    set(END_BUILD OFF)
endif()
