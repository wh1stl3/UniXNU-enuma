// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Pad 5 Pro 5G (enuma / SM8250-AC) camera sensor power sequencing, chip-ID probe,
// RAW10 streaming register tables (OV8856 front, S5KJN1 / OV50C40 rear main), and
// 4-frame ring bridge for 21H461 AppleH9CameraInterface (AppleH9CamIn).
// Board topology verified against .cache/firmware/fdt-live.dts.
#ifndef ENUMA_CAMERA_SENSOR_H
#define ENUMA_CAMERA_SENSOR_H

#include "Pm8008Regulator.h"
#include "Sm8250Camss.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verified GPIOs and clocks from .cache/firmware/fdt-live.dts.
#define ENUMA_CAM_MCLK_HZ               19200000u   // 0x124f800 (19.2 MHz)

#define ENUMA_CAM_REAR_MAIN_MCLK_GPIO   94u         // 0x5e (CAMIF_MCLK0)
#define ENUMA_CAM_REAR_MAIN_RESET_GPIO  93u         // 0x5d (CAM_RESET0)
#define ENUMA_CAM_REAR_DEPTH_MCLK_GPIO  95u         // 0x5f (CAMIF_MCLK1, index 1)
#define ENUMA_CAM_REAR_DEPTH_RESET_GPIO 26u         // 0x1a (CAM_RESET2)
#define ENUMA_CAM_FRONT_MCLK_GPIO       97u         // 0x61 (CAMIF_MCLK3)
#define ENUMA_CAM_FRONT_RESET_GPIO      109u        // 0x6d (CAM_RESET3)

// Sensor I2C 7-bit addresses & verified chip IDs (probed on real enuma hardware).
#define OV8856_I2C_ADDR7                0x10u
#define OV8856_REG_CHIP_ID_HI           0x300Bu
#define OV8856_REG_CHIP_ID_LO           0x300Cu
#define OV8856_CHIP_ID                  0x885Au
#define OV8856_REG_STREAM_CTRL          0x0100u

#define S5KJN1_I2C_ADDR7                0x2Du
#define S5KJN1_REG_CHIP_ID              0x0000u
#define S5KJN1_CHIP_ID                  0x38E1u
#define S5KJN1_REG_STREAM_CTRL          0x0100u

#define OV50C40_I2C_ADDR7               0x10u
#define OV50C40_REG_CHIP_ID_BANK        0x300Au       // 0x56
#define OV50C40_REG_CHIP_ID_HI          0x300Bu       // 0x50
#define OV50C40_REG_CHIP_ID_LO          0x300Cu       // 0x43
#define OV50C40_CHIP_ID                 0x5043u
#define OV50C40_REG_STREAM_CTRL         0x0100u

// FourCC for MIPI RAW10 packed buffer handoff to 21H461 H6ISPCaptureDevice.
#define ENUMA_H6ISP_PIXFMT_RAW10        0x72313070u // 'r10p'

// Error codes.
#define ENUMA_CAM_OK                    0
#define ENUMA_CAM_ERR_INVAL             (-22)
#define ENUMA_CAM_ERR_NODEV             (-19)
#define ENUMA_CAM_ERR_IO                (-5)
#define ENUMA_CAM_ERR_STATE             (-77)
#define ENUMA_CAM_ERR_AGAIN             (-11)

enum enuma_camera_id {
    ENUMA_CAM_REAR_MAIN = 0,    // cam-sensor@0: cci0 m0, csiphy1, S5KJN1 / OV50C40
    ENUMA_CAM_REAR_DEPTH = 1,   // cam-sensor@1: cci0 m1, csiphy0
    ENUMA_CAM_FRONT = 2,        // cam-sensor@2: cci1 m1, csiphy4, OV8856
    ENUMA_CAM_COUNT = 3,
};

enum enuma_sensor_model {
    ENUMA_SENSOR_UNKNOWN = 0,
    ENUMA_SENSOR_OV8856 = 1,
    ENUMA_SENSOR_S5KJN1 = 2,
    ENUMA_SENSOR_OV50C40 = 3,
};

struct enuma_cam_board_cfg {
    enum enuma_camera_id id;
    uint8_t cci_bus;
    uint8_t cci_master;
    uint8_t csiphy_index;
    uint8_t mclk_gpio;
    uint8_t reset_gpio;
    uint32_t mclk_hz;
    enum pm8008_ldo_id avdd_ldo;
    uint16_t avdd_mv;
    bool has_pm8008_dvdd;
    enum pm8008_ldo_id dvdd_ldo;
    uint16_t dvdd_mv;
    bool has_afvdd;
    enum pm8008_ldo_id afvdd_ldo;
    uint16_t afvdd_mv;
    uint16_t vio_mv;
    uint16_t pos_roll_deg;
    uint16_t pos_pitch_deg;
    uint16_t pos_yaw_deg;
};

struct enuma_cam_platform_ops {
    void *ctx;
    int (*set_vio_1v8)(void *ctx, bool enable);
    int (*set_ext_dvdd_1v2)(void *ctx, bool enable); // Only used by rear depth (pm8150a_l2)
    int (*set_mclk)(void *ctx, uint8_t gpio, uint32_t freq_hz);
    int (*set_reset_gpio)(void *ctx, uint8_t gpio, bool high);
    void (*delay_us)(void *ctx, unsigned us);
};

// Metadata bridge descriptor for 21H461 H6ISPCaptureDevice 4-frame ring consumer.
struct enuma_h6isp_frame_desc {
    uint8_t slot_index;
    enum enuma_camera_id camera_id;
    enum enuma_sensor_model sensor_model;
    uint32_t sequence;
    uint64_t timestamp_ns;
    uint64_t iova;
    uint32_t size_bytes;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t pixel_format;      // ENUMA_H6ISP_PIXFMT_RAW10
    uint32_t exposure_lines;
    uint16_t analog_gain_q8;
};

struct enuma_camera_dev {
    const struct enuma_cam_board_cfg *board;
    struct pm8008_dev *pm8008;
    struct sm8250_cci *cci;
    struct sm8250_csiphy *csiphy;
    struct sm8250_camss_rdi_pipe *rdi_pipe;
    struct sm8250_mmio_ops csiphy_io;
    struct enuma_cam_platform_ops plat;

    enum enuma_sensor_model model;
    uint8_t active_i2c_addr7;
    uint16_t probed_chip_id;
    uint32_t width;
    uint32_t height;
    uint32_t exposure_lines;
    uint16_t analog_gain_q8;
    enum sm8250_csiphy_mode phy_mode;
    uint8_t num_lanes;
    uint32_t link_freq_mhz;

    bool powered;
    bool streaming;
};

// Returns verified board configuration for a given enuma camera ID.
const struct enuma_cam_board_cfg *enuma_cam_get_board_cfg(enum enuma_camera_id id);

// Binds subsystem handles to a camera device instance (no hardware I/O yet).
int enuma_cam_bind(struct enuma_camera_dev *cam,
                   enum enuma_camera_id id,
                   struct pm8008_dev *pm8008,
                   struct sm8250_cci *cci,
                   struct sm8250_csiphy *csiphy,
                   const struct sm8250_mmio_ops *csiphy_io,
                   struct sm8250_camss_rdi_pipe *rdi_pipe,
                   const struct enuma_cam_platform_ops *plat);

// Powers up rails/MCLK/reset in strict sequence and probes sensor chip ID over CCI.
// Automatically rolls back power/clock/reset on any failure.
int enuma_cam_open(struct enuma_camera_dev *cam);

// Powers down sensor (stops streaming first if active) in reverse sequence.
int enuma_cam_close(struct enuma_camera_dev *cam);

// Configures CSIPHY + CSID-lite0 + IFE-lite0 4-frame RDI ring, programs RAW10 sensor table,
// and enables sensor streaming. Rolls back CamSS + sensor stream on error.
int enuma_cam_start_stream(struct enuma_camera_dev *cam,
                           enum sm8250_csiphy_mode preferred_phy_mode,
                           const uint64_t ring_iovas[SM8250_CAMSS_RING_FRAMES],
                           uint32_t buf_size_bytes);

// Stops sensor streaming and halts IFE-lite0 + CSID-lite0 + CSIPHY.
int enuma_cam_stop_stream(struct enuma_camera_dev *cam);

// Processes an IFE-lite0 frame-done/overflow IRQ for this camera's 4-frame ring.
int enuma_cam_handle_ife_irq(struct enuma_camera_dev *cam, uint64_t now_ns);

// 21H461 H6ISPCaptureDevice 4-frame ring bridge: dequeue oldest READY RAW10 frame.
int enuma_cam_h6isp_dequeue_frame(struct enuma_camera_dev *cam,
                                  struct enuma_h6isp_frame_desc *out_desc);

// 21H461 H6ISPCaptureDevice 4-frame ring bridge: return consumed frame slot to DMA ring.
int enuma_cam_h6isp_requeue_frame(struct enuma_camera_dev *cam, uint8_t slot_index);

// #22: Coupled exposure + analog gain AE step (pure C11, host-testable).
// Linear RAW target mean [46, 72] (~56-62, avoiding sqrt-gamma highlight blowout/desaturation);
// raises exposure up to exp_max (below VTS) first, then ramps analog gain up to gain_max.
static inline bool enuma_cam_ae_step(uint32_t mean,
                                     uint32_t exp_min,
                                     uint32_t exp_max,
                                     uint32_t gain_min,
                                     uint32_t gain_max,
                                     uint32_t *io_exp,
                                     uint32_t *io_gain)
{
    if (!io_exp || !io_gain) return false;
    uint32_t exp = *io_exp;
    uint32_t gain = *io_gain;
    if (exp < exp_min) exp = exp_min;
    if (exp > exp_max) exp = exp_max;
    if (gain < gain_min) gain = gain_min;
    if (gain > gain_max) gain = gain_max;

    bool changed = false;
    if (mean < 76u) {
        if (exp < exp_max) {
            uint32_t next = (exp * 5u + 3u) / 4u;
            if (next <= exp) next = exp + 1u;
            if (next > exp_max) next = exp_max;
            exp = next;
            changed = true;
        } else if (gain < gain_max) {
            uint32_t next = (gain * 5u + 3u) / 4u;
            if (next <= gain) next = gain + 1u;
            if (next > gain_max) next = gain_max;
            gain = next;
            changed = true;
        }
    } else if (mean > 112u) {
        if (gain > gain_min) {
            uint32_t next = (gain * 4u) / 5u;
            if (next >= gain) next = gain - 1u;
            if (next < gain_min) next = gain_min;
            gain = next;
            changed = true;
        } else if (exp > exp_min) {
            uint32_t next = (exp * 4u) / 5u;
            if (next >= exp) next = exp - 1u;
            if (next < exp_min) next = exp_min;
            exp = next;
            changed = true;
        }
    }
    if (exp != *io_exp || gain != *io_gain) {
        *io_exp = exp;
        *io_gain = gain;
        return true;
    }
    return changed;
}

#ifdef __cplusplus
}
#endif

#endif // ENUMA_CAMERA_SENSOR_H
