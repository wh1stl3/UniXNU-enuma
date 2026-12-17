/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Apps SMMU / peripheral bringup serialization lock + lockscreen flip barrier for enuma.
 * Reference: pubglite55-UniXNU-nuwa/package/AppsSmmuLock.h @ 2b6a816 (BSD-2-Clause-Patent).
 */
#ifndef ENUMA_APPS_SMMU_LOCK_H
#define ENUMA_APPS_SMMU_LOCK_H

#include <stdint.h>

extern "C" bool enuma_apps_smmu_lock(void) __attribute__((weak_import));
extern "C" void enuma_apps_smmu_unlock(void) __attribute__((weak_import));
extern "C" void enuma_wait_lockscreen_flips(uint32_t target_flips, uint32_t max_wait_ms) __attribute__((weak_import));

class AppsSmmuLock {
    bool held;
public:
    AppsSmmuLock() : held(&enuma_apps_smmu_lock && &enuma_apps_smmu_unlock && enuma_apps_smmu_lock()) {}
    ~AppsSmmuLock() { unlock(); }
    void unlock() { if (held) { held = false; enuma_apps_smmu_unlock(); } }
    bool ready() const { return held || !(&enuma_apps_smmu_lock); }
    void transfer() { held = false; }
    AppsSmmuLock(const AppsSmmuLock &) = delete;
    AppsSmmuLock &operator=(const AppsSmmuLock &) = delete;
};

#endif // ENUMA_APPS_SMMU_LOCK_H
