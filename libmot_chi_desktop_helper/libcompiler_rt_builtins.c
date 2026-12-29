/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// The original helper exported these compiler-rt long-double helpers
// implicitly, and the camera blobs import them from it.
#include "../../../external/compiler-rt/lib/builtins/comparetf2.c"
#include "../../../external/compiler-rt/lib/builtins/floatditf.c"
#include "../../../external/compiler-rt/lib/builtins/multf3.c"
