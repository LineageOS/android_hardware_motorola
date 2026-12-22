#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

SEPOLICY_PLATFORM := $(subst device/qcom/sepolicy_vndr/,,$(SEPOLICY_PATH))

BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor \
    hardware/motorola/sepolicy/qti/vendor/$(SEPOLICY_PLATFORM)

# The ArcSoft face HAL (hardware/motorola/aidl/face) is a camera provider and graphics
# allocator client and needs the GPU node for gralloc, which the stock hal_face policy
# does not grant. It declares its own domain, so it is added for every device that uses
# this directory: a device that does not ship the HAL simply never loads the binary, and
# a device with a different face implementation gets a domain of its own rather than
# inheriting these rules.
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor-face-arcsoft

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/private \
    hardware/motorola/sepolicy/qti/private/$(SEPOLICY_PLATFORM)

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/public \
    hardware/motorola/sepolicy/qti/public/$(SEPOLICY_PLATFORM)

ifneq ($(SEPOLICY_PLATFORM), legacy-um)
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor/common-um

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/private/common-um

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/public/common-um
endif
