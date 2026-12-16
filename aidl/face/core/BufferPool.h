/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace motoface {

// Bookkeeping for a fixed pool of camera buffers, independent of what a buffer is.
//
// The camera AIDL contract it serves:
//  * a buffer is identified to the HAL by a unique, non-zero bufferId (0 means
//    "no buffer"); here id = slot + 1;
//  * the first time a buffer is handed to the HAL its handle is sent along with
//    the id, afterwards only the id (needsHandle());
//  * a buffer is either free or owned by the HAL; returning one twice must never
//    put it in the free list twice (release() refuses).
//
// Not thread safe: the caller serialises access.
class BufferPool {
  public:
    explicit BufferPool(size_t size = 0) { reset(size); }

    void reset(size_t size) {
        mFree.clear();
        mOwned.assign(size, 0);
        mHandleSent.assign(size, 0);
        for (size_t i = 0; i < size; i++) mFree.push_back(static_cast<int>(i));
    }

    size_t size() const { return mOwned.size(); }
    size_t freeCount() const { return mFree.size(); }
    size_t outstanding() const { return mOwned.size() - mFree.size(); }

    // Takes the oldest free buffer, or -1 when none is free.
    int acquire() {
        if (mFree.empty()) return -1;
        int slot = mFree.front();
        mFree.pop_front();
        mOwned[slot] = 1;
        return slot;
    }

    // Gives a buffer back. False when the slot is unknown or already free.
    bool release(int slot) {
        if (slot < 0 || static_cast<size_t>(slot) >= mOwned.size() || !mOwned[slot]) return false;
        mOwned[slot] = 0;
        mFree.push_back(slot);
        return true;
    }

    bool needsHandle(int slot) const {
        return slot >= 0 && static_cast<size_t>(slot) < mHandleSent.size() && !mHandleSent[slot];
    }
    void markHandleSent(int slot) {
        if (slot >= 0 && static_cast<size_t>(slot) < mHandleSent.size()) mHandleSent[slot] = 1;
    }

    static int64_t idOf(int slot) { return static_cast<int64_t>(slot) + 1; }
    // The slot a bufferId stands for, or -1 for 0 / unknown ids.
    int slotOf(int64_t id) const {
        return (id >= 1 && id <= static_cast<int64_t>(mOwned.size())) ? static_cast<int>(id - 1)
                                                                       : -1;
    }

  private:
    std::deque<int> mFree;
    std::vector<uint8_t> mOwned;
    std::vector<uint8_t> mHandleSent;
};

}  // namespace motoface
