# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# (Not part of the boilerplate)
# This example uses an extra component for common functions such as Wi-Fi and Ethernet connection.
# set(EXTRA_COMPONENT_DIRS $ENV{IDF_PATH}/examples/common_components/protocol_examples_common)

# Optional, private builds only: sdkconfig.defaults.heatbit pre-seeds the
# Heatbit app link endpoint settings. It is gitignored and never committed.
# Public builds have no endpoints; owners set them at runtime
# (docs/heatbit-app-link.md).
set(HEATBIT_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.heatbit")
if(EXISTS "${HEATBIT_DEFAULTS}")
    file(READ "${HEATBIT_DEFAULTS}" _hb_defaults)
    # Static guard: no Heatbit OTA or certificate enrollment in this build.
    if(_hb_defaults MATCHES "CONFIG_HEATBIT_OTA_[A-Z_]+=\"[^\"]" OR _hb_defaults MATCHES "CONFIG_HEATBIT_ENROLL_ENABLED=y")
        message(FATAL_ERROR "sdkconfig.defaults.heatbit sets Heatbit OTA/enrollment options; they are not supported in this firmware")
    endif()
    if(NOT DEFINED SDKCONFIG_DEFAULTS)
        set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.heatbit")
    endif()
    message(STATUS "PRIVATE BUILD: Heatbit endpoint defaults seeded from sdkconfig.defaults.heatbit")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)


project(esp-miner)

# Existing sdkconfig files override sdkconfig.defaults, including revoked roots.
if(NOT CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
   OR NOT CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_NONE
   OR NOT CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE
   OR CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEPRECATED_LIST
   OR NOT CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE_PATH STREQUAL "certificates/cacert-2026-10-20.pem")
    message(FATAL_ERROR "ESP-Miner requires its pinned CA bundle. Update the certificate bundle settings in sdkconfig to match sdkconfig.defaults; see certificates/README.md.")
endif()

