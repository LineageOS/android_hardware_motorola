#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

SEPOLICY_PLATFORM := $(subst device/qcom/sepolicy_vndr/,,$(SEPOLICY_PATH))

BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor

# The vendor face engine is labelled vendor_biometricsface_exec, which is QTI's
# type and only exists on the TARGET_BOARD_PLATFORM values whose qva policy
# defines it (lahaina, taro, kalama, ...). holi - the sm6375/sm4350/sm4375
# family - defines no such type, so an unconditional label would make those
# products' vendor policy fail checkfc on an unknown type. Keep the label in its
# own directory and add it only where QTI ships that type's
# hal_biometricsface.te.
FACE_ENGINE_QVA_DIR := $(if $(TARGET_SEPOLICY_DIR),$(TARGET_SEPOLICY_DIR),$(TARGET_BOARD_PLATFORM))
FACE_ENGINE_QTI_DIR := $(TOP)/device/qcom/sepolicy_vndr/$(SEPOLICY_PLATFORM)/qva/vendor/$(FACE_ENGINE_QVA_DIR)
ifneq (,$(wildcard $(FACE_ENGINE_QTI_DIR)/hal_biometricsface.te))
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor-face-engine
else ifeq ($(TARGET_BOARD_PLATFORM),holi)
# holi has no vendor_biometricsface, so the engine gets the equivalent
# hal_face_engine domain and label from this directory instead.
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor-face-engine-holi
endif

# The ArcSoft face implementation (hardware/motorola/aidl/face, the same switch as
# MOTOROLA_FACE.HAS_ARCSOFT_FACE_UNLOCK in Soong) is a camera provider and graphics allocator
# client and needs the GPU node for gralloc. Its rules are kept out of vendor/, which every
# device using this directory shares, and out of the face-engine branch above: that one is
# about QTI's HIDL engine label, not about which implementation the device runs. The directory
# must come after vendor/, which declares hal_face_motorola.
#
# The device must define the variable in its BoardConfig, BEFORE this file is included, and
# derive the Soong switch from it so there is a single source of truth:
#   MOTOROLA_FACE_HAS_ARCSOFT_FACE_UNLOCK := true
#   $(call soong_config_set_bool,MOTOROLA_FACE,HAS_ARCSOFT_FACE_UNLOCK,$(MOTOROLA_FACE_HAS_ARCSOFT_FACE_UNLOCK))
# (soong_config_set_bool does not define MOTOROLA_FACE_HAS_ARCSOFT_FACE_UNLOCK itself.)
ifeq ($(MOTOROLA_FACE_HAS_ARCSOFT_FACE_UNLOCK),true)
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor-face-arcsoft
endif

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/private

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/public

ifneq ($(SEPOLICY_PLATFORM), legacy-um)
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/vendor/common-um

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/private/common-um

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/motorola/sepolicy/qti/public/common-um
endif
