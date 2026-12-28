/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <vector>

#include "Nv21.h"

namespace motoface {

// ArcSoft's FaceID SDK ships a liveness component (ArcSoft_LiveFace), but it is not
// among the ten functions the SDK exports (ARC_FI_Init, DetectFace,
// ExtractFeaturesForRegister, Recognize, Reset, SetRegisterData,
// SetDeviceUniqueTag, SetProcessDataType, Uninit, GetVersion), and control-flow
// analysis of the binary found no direct call from any of them into that
// component. There is no supported way for this HAL to ask the vendor SDK
// whether a face is live; calling an unexported internal address would be
// unsupported ABI that can silently break or do nothing on the next SDK
// update, so this does not do that.
//
// What ReplayGuard adds instead, in our own code: a frozen-input check. It
// flags an authentication attempt where the SDK keeps reporting a match but
// the frames it is being shown are not changing. That stops the simplest
// possible attack, replaying one fixed image, but nothing more: a printed
// photo held in a hand, a photo moved slightly, or a video all vary from
// frame to frame and pass this check exactly like a real face does. It must
// not be described as anti-spoofing or liveness detection to a person; it is
// a sanity check that the input is not a frozen loop.
//
// It also cannot tell a change in the SCENE from a change in the LIGHT: a
// uniform shift (someone turns a lamp on, a cloud passes, auto-exposure
// settles) moves every sampled luma value together and reads as "changed"
// exactly like a real face would, even over a perfectly still photo. A
// deliberately held-still spoof in stable lighting is the one case this does
// not catch; it only rules out a bit-for-bit frozen or replayed frame.
//
// The signature is a fixed, sparse set of luma samples (cheap: no full-frame
// copy or compare), and two frames are "the same" when every sampled value is
// within a small tolerance, which absorbs ordinary sensor noise on a static
// scene without requiring bit-exact frames.
class ReplayGuard {
  public:
    // Forgets any previous frame; call at the start of each authentication attempt.
    void reset();

    // Feeds one frame that the matcher accepted (a Match or NoMatch verdict; a
    // NoFace frame carries no useful picture and should not be fed). Returns true
    // once at least one real change from the previous fed frame has been seen
    // (so always false on the first frame of an attempt).
    bool feed(const Nv21Frame& frame);

  private:
    bool mHasPrevious = false;
    bool mChanged = false;
    std::vector<uint8_t> mPrevious;  // sampled luma values, see Nv21.cpp
};

}  // namespace motoface
