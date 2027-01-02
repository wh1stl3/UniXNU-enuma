/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared mutex for SM8250 QUPv3_2 SE1 (i2c@0x00884000, qup15) shared between
 * dual charge pumps (BQ25970/SC8551 @ 0x65/0x66) and camera PM8008 (@ 0x08/0x09).
 */
#ifndef ENUMA_I2C884_LOCK_H
#define ENUMA_I2C884_LOCK_H

#ifdef __cplusplus
extern "C" {
#endif

bool enuma_i2c884_lock(void) __attribute__((weak_import));
void enuma_i2c884_unlock(void) __attribute__((weak_import));

#ifdef __cplusplus
}

class EnumaI2c884Lock {
    bool held;
public:
    EnumaI2c884Lock()
        : held(&enuma_i2c884_lock && &enuma_i2c884_unlock && enuma_i2c884_lock()) {}
    ~EnumaI2c884Lock() { unlock(); }
    void unlock() {
        if (held) {
            held = false;
            enuma_i2c884_unlock();
        }
    }
    bool ready() const { return held || !(&enuma_i2c884_lock); }
    EnumaI2c884Lock(const EnumaI2c884Lock &) = delete;
    EnumaI2c884Lock &operator=(const EnumaI2c884Lock &) = delete;
};
#endif

#endif // ENUMA_I2C884_LOCK_H
