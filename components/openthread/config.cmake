# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

# Use the same device configuration for the IDF component and Linux OT targets.
if(CONFIG_OPENTHREAD_RADIO)
    set(ot_role "radio")
    set(device_type "OPENTHREAD_RADIO=1")
elseif(CONFIG_OPENTHREAD_FTD)
    set(ot_role "ftd")
    set(device_type "OPENTHREAD_FTD=1")
elseif(CONFIG_OPENTHREAD_MTD)
    set(ot_role "mtd")
    set(device_type "OPENTHREAD_MTD=1")
elseif(CONFIG_OPENTHREAD_SPINEL_ONLY)
    set(ot_role "spinel")
endif()

set(ot_config_header "openthread-core-esp32x-${ot_role}-config.h")
set(ot_config_definitions
    ${device_type}
    "OPENTHREAD_CONFIG_FILE=\"${ot_config_header}\""
    "OPENTHREAD_PROJECT_LIB_CONFIG_FILE=\"${ot_config_header}\"")

set(ot_private_include_dirs
    "openthread/examples/platforms"
    "openthread/src"
    "openthread/src/core"
    "openthread/src/include"
    "openthread/src/lib"
    "openthread/src/lib/hdlc"
    "openthread/src/lib/spinel"
    "openthread/src/ncp"
    "private_include")

set(ot_needs_br OFF)
if(CONFIG_OPENTHREAD_BORDER_ROUTER OR CONFIG_OPENTHREAD_RADIO_TREL)
    set(ot_needs_br ON)
endif()
