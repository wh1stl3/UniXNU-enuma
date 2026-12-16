// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Pad 5 Pro 5G (enuma / SM8250-AC) camera sensor driver + 21H461 H6ISPCaptureDevice bridge.
#include "EnumaCameraSensor.h"

// Verified board descriptors from .cache/firmware/fdt-live.dts.
static const struct enuma_cam_board_cfg k_enuma_cam_boards[ENUMA_CAM_COUNT] = {
    // ENUMA_CAM_REAR_MAIN (qcom,cam-sensor@0)
    {
        .id = ENUMA_CAM_REAR_MAIN,
        .cci_bus = 0u,
        .cci_master = 0u,
        .csiphy_index = 1u,
        .mclk_gpio = ENUMA_CAM_REAR_MAIN_MCLK_GPIO,
        .reset_gpio = ENUMA_CAM_REAR_MAIN_RESET_GPIO,
        .mclk_hz = ENUMA_CAM_MCLK_HZ,
        .avdd_ldo = PM8008_LDO7,
        .avdd_mv = 2800u,
        .has_pm8008_dvdd = true,
        .dvdd_ldo = PM8008_LDO2,
        .dvdd_mv = 1200u,
        .has_afvdd = true,
        .afvdd_ldo = PM8008_LDO4,
        .afvdd_mv = 2800u,
        .vio_mv = 1800u,
        .pos_roll_deg = 90u,
        .pos_pitch_deg = 0u,
        .pos_yaw_deg = 180u,
    },
    // ENUMA_CAM_REAR_DEPTH (qcom,cam-sensor@1)
    {
        .id = ENUMA_CAM_REAR_DEPTH,
        .cci_bus = 0u,
        .cci_master = 1u,
        .csiphy_index = 0u,
        .mclk_gpio = ENUMA_CAM_REAR_DEPTH_MCLK_GPIO,
        .reset_gpio = ENUMA_CAM_REAR_DEPTH_RESET_GPIO,
        .mclk_hz = ENUMA_CAM_MCLK_HZ,
        .avdd_ldo = PM8008_LDO3,
        .avdd_mv = 2800u,
        .has_pm8008_dvdd = false,
        .dvdd_ldo = PM8008_LDO1,
        .dvdd_mv = 1200u,
        .has_afvdd = false,
        .afvdd_ldo = PM8008_LDO4,
        .afvdd_mv = 0u,
        .vio_mv = 1800u,
        .pos_roll_deg = 90u,
        .pos_pitch_deg = 0u,
        .pos_yaw_deg = 180u,
    },
    // ENUMA_CAM_FRONT (qcom,cam-sensor@2)
    {
        .id = ENUMA_CAM_FRONT,
        .cci_bus = 1u,
        .cci_master = 1u,
        .csiphy_index = 4u,
        .mclk_gpio = ENUMA_CAM_FRONT_MCLK_GPIO,
        .reset_gpio = ENUMA_CAM_FRONT_RESET_GPIO,
        .mclk_hz = ENUMA_CAM_MCLK_HZ,
        .avdd_ldo = PM8008_LDO5,
        .avdd_mv = 2800u,
        .has_pm8008_dvdd = true,
        .dvdd_ldo = PM8008_LDO1,
        .dvdd_mv = 1200u,
        .has_afvdd = false,
        .afvdd_ldo = PM8008_LDO4,
        .afvdd_mv = 0u,
        .vio_mv = 1800u,
        .pos_roll_deg = 270u,
        .pos_pitch_deg = 0u,
        .pos_yaw_deg = 0u,
    },
};

// ============================================================================
// Sensor RAW10 Streaming Register Tables
// ============================================================================

// Front OV8856: 1632x1224 (2x2 binned 30fps RAW10, 4-lane D-PHY, 19.2 MHz MCLK).
static const struct sm8250_cci_reg_op k_ov8856_raw10_init[] = {
    { 0x0103u, 0x01u, 5000u }, // Software reset
    { 0x0100u, 0x00u,    0u }, // Software standby
    { 0x0302u, 0x3Cu,    0u }, // PLL1 multiplier (19.2 MHz -> 720 Mbps/lane)
    { 0x0303u, 0x01u,    0u }, // PLL1 divider
    { 0x3022u, 0x01u,    0u }, // MIPI 4-lane enable
    { 0x366Eu, 0x08u,    0u }, // Analog 10-bit ADC
    { 0x3808u, 0x06u,    0u }, // X output size H = 1632 (0x0660)
    { 0x3809u, 0x60u,    0u }, // X output size L
    { 0x380Au, 0x04u,    0u }, // Y output size H = 1224 (0x04C8)
    { 0x380Bu, 0xC8u,    0u }, // Y output size L
    { 0x380Cu, 0x07u,    0u }, // HTS H = 1932
    { 0x380Du, 0x8Cu,    0u }, // HTS L
    { 0x380Eu, 0x09u,    0u }, // VTS H = 2482
    { 0x380Fu, 0xB2u,    0u }, // VTS L
    { 0x4837u, 0x16u,    0u }, // MIPI global timing (RAW10)
    { 0x3501u, 0x4Cu,    0u }, // Default exposure lines
    { 0x3508u, 0x01u,    0u }, // Default analog gain 1.0x
};

// Rear Main S5KJN1: 2040x1536 (4-in-1 binned 30fps RAW10, 16-bit reg/data, 19.2 MHz MCLK).
static const struct sm8250_cci_reg_op k_s5kjn1_raw10_init[] = {
    { 0x6028u, 0x4000u,    0u }, // Direct page select
    { 0x0103u, 0x0100u, 5000u }, // Software reset
    { 0x0100u, 0x0000u,    0u }, // Standby
    { 0x0112u, 0x0A0Au,    0u }, // CSI data format: RAW10 (10-bit / 10-bit)
    { 0x034Cu, 0x07F8u,    0u }, // X output size = 2040
    { 0x034Eu, 0x0600u,    0u }, // Y output size = 1536
    { 0x0340u, 0x0C80u,    0u }, // Frame length lines (VTS)
    { 0x0342u, 0x1700u,    0u }, // Line length pck (HTS)
    { 0x0202u, 0x0400u,    0u }, // Coarse integration time
    { 0x0204u, 0x0020u,    0u }, // Analog gain 1.0x
};

// Rear Main alternate OV50C40: 2048x1536 (4-in-1 binned 30fps RAW10, 16-bit reg / 8-bit data).
static const struct sm8250_cci_reg_op k_ov50c40_raw10_init[] = {
    { 0x0103u, 0x01u, 5000u }, // Software reset
    { 0x0100u, 0x00u,    0u }, // Standby
    { 0x3808u, 0x08u,    0u }, // X output size H = 2048 (0x0800)
    { 0x3809u, 0x00u,    0u }, // X output size L
    { 0x380Au, 0x06u,    0u }, // Y output size H = 1536 (0x0600)
    { 0x380Bu, 0x00u,    0u }, // Y output size L
    { 0x481Bu, 0x3Cu,    0u }, // MIPI RAW10 timing
    { 0x3501u, 0x04u,    0u }, // Default exposure H
    { 0x3502u, 0x00u,    0u }, // Default exposure L
};

static void plat_delay(const struct enuma_camera_dev *cam, unsigned us) {
    if (cam != NULL && cam->plat.delay_us != NULL) {
        cam->plat.delay_us(cam->plat.ctx, us);
    }
}

const struct enuma_cam_board_cfg *enuma_cam_get_board_cfg(enum enuma_camera_id id) {
    if ((unsigned)id >= (unsigned)ENUMA_CAM_COUNT) {
        return NULL;
    }
    return &k_enuma_cam_boards[(unsigned)id];
}

int enuma_cam_bind(struct enuma_camera_dev *cam,
                   enum enuma_camera_id id,
                   struct pm8008_dev *pm8008,
                   struct sm8250_cci *cci,
                   struct sm8250_csiphy *csiphy,
                   const struct sm8250_mmio_ops *csiphy_io,
                   struct sm8250_camss_rdi_pipe *rdi_pipe,
                   const struct enuma_cam_platform_ops *plat) {
    const struct enuma_cam_board_cfg *board = enuma_cam_get_board_cfg(id);
    if (cam == NULL || board == NULL || pm8008 == NULL || cci == NULL ||
        csiphy == NULL || csiphy_io == NULL || rdi_pipe == NULL || plat == NULL) {
        return ENUMA_CAM_ERR_INVAL;
    }
    if (cci->bus_id != board->cci_bus) {
        return ENUMA_CAM_ERR_INVAL;
    }

    for (size_t i = 0u; i < sizeof(*cam); i++) {
        ((uint8_t *)cam)[i] = 0u;
    }
    cam->board = board;
    cam->pm8008 = pm8008;
    cam->cci = cci;
    cam->csiphy = csiphy;
    cam->csiphy_io = *csiphy_io;
    cam->rdi_pipe = rdi_pipe;
    cam->plat = *plat;
    return ENUMA_CAM_OK;
}

static void power_down_partial(struct enuma_camera_dev *cam,
                               bool reset_set, bool mclk_on,
                               bool dvdd_on, bool avdd_on, bool vio_on) {
    const struct enuma_cam_board_cfg *b = cam->board;
    if (reset_set && cam->plat.set_reset_gpio != NULL) {
        (void)cam->plat.set_reset_gpio(cam->plat.ctx, b->reset_gpio, false);
        plat_delay(cam, 500u);
    }
    if (mclk_on && cam->plat.set_mclk != NULL) {
        (void)cam->plat.set_mclk(cam->plat.ctx, b->mclk_gpio, 0u);
    }
    if (dvdd_on) {
        if (b->has_pm8008_dvdd) {
            (void)pm8008_ldo_disable(cam->pm8008, b->dvdd_ldo);
        } else if (cam->plat.set_ext_dvdd_1v2 != NULL) {
            (void)cam->plat.set_ext_dvdd_1v2(cam->plat.ctx, false);
        }
    }
    if (avdd_on) {
        (void)pm8008_ldo_disable(cam->pm8008, b->avdd_ldo);
    }
    if (vio_on && cam->plat.set_vio_1v8 != NULL) {
        (void)cam->plat.set_vio_1v8(cam->plat.ctx, false);
    }
}

static int probe_ov8856(struct enuma_camera_dev *cam) {
    uint16_t hi = 0u;
    uint16_t lo = 0u;
    int rc = sm8250_cci_read_reg(cam->cci, cam->board->cci_master, OV8856_I2C_ADDR7,
                                 SM8250_CCI_ADDR_16BIT, OV8856_REG_CHIP_ID_HI,
                                 SM8250_CCI_DATA_8BIT, &hi);
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_NODEV;
    }
    rc = sm8250_cci_read_reg(cam->cci, cam->board->cci_master, OV8856_I2C_ADDR7,
                             SM8250_CCI_ADDR_16BIT, OV8856_REG_CHIP_ID_LO,
                             SM8250_CCI_DATA_8BIT, &lo);
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_NODEV;
    }
    uint16_t id = (uint16_t)(((hi & 0xFFu) << 8) | (lo & 0xFFu));
    if (id != OV8856_CHIP_ID) {
        return ENUMA_CAM_ERR_NODEV;
    }

    cam->model = ENUMA_SENSOR_OV8856;
    cam->active_i2c_addr7 = OV8856_I2C_ADDR7;
    cam->probed_chip_id = id;
    cam->width = 1632u;
    cam->height = 1224u;
    cam->exposure_lines = 0x4Cu;
    cam->analog_gain_q8 = 0x0100u;
    cam->num_lanes = 4u;
    cam->link_freq_mhz = 720u;
    return ENUMA_CAM_OK;
}

static int probe_s5kjn1(struct enuma_camera_dev *cam) {
    uint16_t id = 0u;
    int rc = sm8250_cci_read_reg(cam->cci, cam->board->cci_master, S5KJN1_I2C_ADDR7,
                                 SM8250_CCI_ADDR_16BIT, S5KJN1_REG_CHIP_ID,
                                 SM8250_CCI_DATA_16BIT, &id);
    if (rc != CAMSS_OK || id != S5KJN1_CHIP_ID) {
        return ENUMA_CAM_ERR_NODEV;
    }

    cam->model = ENUMA_SENSOR_S5KJN1;
    cam->active_i2c_addr7 = S5KJN1_I2C_ADDR7;
    cam->probed_chip_id = id;
    cam->width = 2040u;
    cam->height = 1536u;
    cam->exposure_lines = 0x0400u;
    cam->analog_gain_q8 = 0x0100u;
    cam->num_lanes = 4u;
    cam->link_freq_mhz = 1400u;
    return ENUMA_CAM_OK;
}

static int probe_ov50c40(struct enuma_camera_dev *cam) {
    uint16_t hi = 0u;
    uint16_t lo = 0u;
    int rc = sm8250_cci_read_reg(cam->cci, cam->board->cci_master, OV50C40_I2C_ADDR7,
                                 SM8250_CCI_ADDR_16BIT, OV50C40_REG_CHIP_ID_HI,
                                 SM8250_CCI_DATA_8BIT, &hi);
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_NODEV;
    }
    rc = sm8250_cci_read_reg(cam->cci, cam->board->cci_master, OV50C40_I2C_ADDR7,
                             SM8250_CCI_ADDR_16BIT, OV50C40_REG_CHIP_ID_LO,
                             SM8250_CCI_DATA_8BIT, &lo);
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_NODEV;
    }
    uint16_t id = (uint16_t)(((hi & 0xFFu) << 8) | (lo & 0xFFu));
    if (id != OV50C40_CHIP_ID) {
        return ENUMA_CAM_ERR_NODEV;
    }

    cam->model = ENUMA_SENSOR_OV50C40;
    cam->active_i2c_addr7 = OV50C40_I2C_ADDR7;
    cam->probed_chip_id = id;
    cam->width = 2048u;
    cam->height = 1536u;
    cam->exposure_lines = 0x0400u;
    cam->analog_gain_q8 = 0x0100u;
    cam->num_lanes = 4u;
    cam->link_freq_mhz = 1500u;
    return ENUMA_CAM_OK;
}

int enuma_cam_open(struct enuma_camera_dev *cam) {
    if (cam == NULL || cam->board == NULL) {
        return ENUMA_CAM_ERR_INVAL;
    }
    if (cam->powered) {
        return ENUMA_CAM_ERR_STATE;
    }

    const struct enuma_cam_board_cfg *b = cam->board;
    bool vio_on = false;
    bool avdd_on = false;
    bool dvdd_on = false;
    bool mclk_on = false;
    bool reset_high = false;

    // 1. Hold reset LOW before applying rails.
    if (cam->plat.set_reset_gpio != NULL) {
        int rc = cam->plat.set_reset_gpio(cam->plat.ctx, b->reset_gpio, false);
        if (rc != 0) {
            return ENUMA_CAM_ERR_IO;
        }
    }

    // 2. Enable VIO 1.8V.
    if (cam->plat.set_vio_1v8 != NULL) {
        if (cam->plat.set_vio_1v8(cam->plat.ctx, true) != 0) {
            goto rollback;
        }
        vio_on = true;
    }

    // 3. Program & enable AVDD on PM8008.
    if (pm8008_ldo_set_voltage_mv(cam->pm8008, b->avdd_ldo, b->avdd_mv, NULL) != PM8008_OK ||
        pm8008_ldo_enable(cam->pm8008, b->avdd_ldo) != PM8008_OK) {
        goto rollback;
    }
    avdd_on = true;

    // 4. Program & enable DVDD (PM8008 L1/L2 or external pm8150a_l2).
    if (b->has_pm8008_dvdd) {
        if (pm8008_ldo_set_voltage_mv(cam->pm8008, b->dvdd_ldo, b->dvdd_mv, NULL) != PM8008_OK ||
            pm8008_ldo_enable(cam->pm8008, b->dvdd_ldo) != PM8008_OK) {
            goto rollback;
        }
        dvdd_on = true;
    } else if (cam->plat.set_ext_dvdd_1v2 != NULL) {
        if (cam->plat.set_ext_dvdd_1v2(cam->plat.ctx, true) != 0) {
            goto rollback;
        }
        dvdd_on = true;
    }

    plat_delay(cam, 1000u);

    // 5. Start 19.2 MHz MCLK.
    if (cam->plat.set_mclk != NULL) {
        if (cam->plat.set_mclk(cam->plat.ctx, b->mclk_gpio, b->mclk_hz) != 0) {
            goto rollback;
        }
        mclk_on = true;
    }
    plat_delay(cam, 500u);

    // 6. Release reset HIGH and wait for sensor internal boot.
    if (cam->plat.set_reset_gpio != NULL) {
        if (cam->plat.set_reset_gpio(cam->plat.ctx, b->reset_gpio, true) != 0) {
            goto rollback;
        }
        reset_high = true;
    }
    plat_delay(cam, 5000u);

    // 7. Probe sensor chip ID over CCI.
    int probe_rc = ENUMA_CAM_ERR_NODEV;
    if (b->id == ENUMA_CAM_FRONT) {
        probe_rc = probe_ov8856(cam);
    } else if (b->id == ENUMA_CAM_REAR_MAIN) {
        probe_rc = probe_s5kjn1(cam);
        if (probe_rc != ENUMA_CAM_OK) {
            probe_rc = probe_ov50c40(cam);
        }
    }

    if (probe_rc != ENUMA_CAM_OK) {
        power_down_partial(cam, reset_high, mclk_on, dvdd_on, avdd_on, vio_on);
        return probe_rc;
    }

    cam->powered = true;
    return ENUMA_CAM_OK;

rollback:
    power_down_partial(cam, reset_high, mclk_on, dvdd_on, avdd_on, vio_on);
    return ENUMA_CAM_ERR_IO;
}

int enuma_cam_close(struct enuma_camera_dev *cam) {
    if (cam == NULL || cam->board == NULL) {
        return ENUMA_CAM_ERR_INVAL;
    }
    if (cam->streaming) {
        (void)enuma_cam_stop_stream(cam);
    }
    if (!cam->powered) {
        return ENUMA_CAM_OK;
    }

    power_down_partial(cam, true, true, true, true, true);
    cam->powered = false;
    cam->model = ENUMA_SENSOR_UNKNOWN;
    cam->probed_chip_id = 0u;
    return ENUMA_CAM_OK;
}

int enuma_cam_start_stream(struct enuma_camera_dev *cam,
                           enum sm8250_csiphy_mode preferred_phy_mode,
                           const uint64_t ring_iovas[SM8250_CAMSS_RING_FRAMES],
                           uint32_t buf_size_bytes) {
    if (cam == NULL || !cam->powered || cam->streaming || ring_iovas == NULL) {
        return ENUMA_CAM_ERR_STATE;
    }

    // OV8856 only supports D-PHY; S5KJN1 and OV50C40 support both D-PHY and C-PHY 3-phase.
    enum sm8250_csiphy_mode mode = preferred_phy_mode;
    uint8_t lanes = cam->num_lanes;
    if (cam->model == ENUMA_SENSOR_OV8856) {
        mode = SM8250_CSIPHY_DPHY;
    } else if (mode == SM8250_CSIPHY_CPHY_3PHASE) {
        lanes = 3u; // 3-trio C-PHY
    }

    // 1. Initialize CSIPHY.
    struct sm8250_csiphy_cfg phy_cfg = {
        .mode = mode,
        .num_lanes = lanes,
        .link_freq_mhz = cam->link_freq_mhz,
        .lane_mask = 0u,
    };
    int rc = sm8250_csiphy_init(cam->csiphy, cam->board->csiphy_index, &cam->csiphy_io, &phy_cfg);
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_IO;
    }

    // 2. Bind 4-frame RAW10 RDI ring and start CSID-lite0 + IFE-lite0.
    struct sm8250_rdi_format fmt = {
        .width = cam->width,
        .height = cam->height,
        .mipi_dt = MIPI_CSI2_DT_RAW10,
        .vc = 0u,
        .phy_sel = cam->board->csiphy_index,
        .num_lanes = lanes,
        .phy_mode = mode,
    };
    rc = sm8250_rdi_ring_bind(cam->rdi_pipe, &fmt, ring_iovas, buf_size_bytes);
    if (rc != CAMSS_OK) {
        (void)sm8250_csiphy_deinit(cam->csiphy);
        return ENUMA_CAM_ERR_INVAL;
    }

    rc = sm8250_rdi_pipe_start(cam->rdi_pipe);
    if (rc != CAMSS_OK) {
        (void)sm8250_csiphy_deinit(cam->csiphy);
        return ENUMA_CAM_ERR_IO;
    }

    // 3. Program sensor RAW10 register table & stream-on over CCI.
    int cci_rc = CAMSS_ERR_INVAL;
    if (cam->model == ENUMA_SENSOR_OV8856) {
        cci_rc = sm8250_cci_write_table(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                        SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                                        k_ov8856_raw10_init,
                                        sizeof(k_ov8856_raw10_init) / sizeof(k_ov8856_raw10_init[0]));
        if (cci_rc == CAMSS_OK) {
            cci_rc = sm8250_cci_write_reg(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                          SM8250_CCI_ADDR_16BIT, OV8856_REG_STREAM_CTRL,
                                          SM8250_CCI_DATA_8BIT, 0x01u);
        }
    } else if (cam->model == ENUMA_SENSOR_S5KJN1) {
        cci_rc = sm8250_cci_write_table(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                        SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_16BIT,
                                        k_s5kjn1_raw10_init,
                                        sizeof(k_s5kjn1_raw10_init) / sizeof(k_s5kjn1_raw10_init[0]));
        if (cci_rc == CAMSS_OK) {
            cci_rc = sm8250_cci_write_reg(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                          SM8250_CCI_ADDR_16BIT, S5KJN1_REG_STREAM_CTRL,
                                          SM8250_CCI_DATA_16BIT, 0x0100u);
        }
    } else if (cam->model == ENUMA_SENSOR_OV50C40) {
        cci_rc = sm8250_cci_write_table(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                        SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                                        k_ov50c40_raw10_init,
                                        sizeof(k_ov50c40_raw10_init) / sizeof(k_ov50c40_raw10_init[0]));
        if (cci_rc == CAMSS_OK) {
            cci_rc = sm8250_cci_write_reg(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                          SM8250_CCI_ADDR_16BIT, OV50C40_REG_STREAM_CTRL,
                                          SM8250_CCI_DATA_8BIT, 0x01u);
        }
    }

    if (cci_rc != CAMSS_OK) {
        (void)sm8250_rdi_pipe_stop(cam->rdi_pipe);
        (void)sm8250_csiphy_deinit(cam->csiphy);
        return ENUMA_CAM_ERR_IO;
    }

    cam->phy_mode = mode;
    cam->streaming = true;
    return ENUMA_CAM_OK;
}

int enuma_cam_stop_stream(struct enuma_camera_dev *cam) {
    if (cam == NULL || !cam->streaming) {
        return ENUMA_CAM_ERR_STATE;
    }

    // 1. Sensor stream-off first.
    if (cam->model == ENUMA_SENSOR_S5KJN1) {
        (void)sm8250_cci_write_reg(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                   SM8250_CCI_ADDR_16BIT, S5KJN1_REG_STREAM_CTRL,
                                   SM8250_CCI_DATA_16BIT, 0x0000u);
    } else if (cam->model == ENUMA_SENSOR_OV8856 || cam->model == ENUMA_SENSOR_OV50C40) {
        (void)sm8250_cci_write_reg(cam->cci, cam->board->cci_master, cam->active_i2c_addr7,
                                   SM8250_CCI_ADDR_16BIT, OV8856_REG_STREAM_CTRL,
                                   SM8250_CCI_DATA_8BIT, 0x00u);
    }

    // 2. Halt IFE-lite0 + CSID-lite0 + CSIPHY.
    (void)sm8250_rdi_pipe_stop(cam->rdi_pipe);
    (void)sm8250_csiphy_deinit(cam->csiphy);
    cam->streaming = false;
    return ENUMA_CAM_OK;
}

int enuma_cam_handle_ife_irq(struct enuma_camera_dev *cam, uint64_t now_ns) {
    if (cam == NULL || !cam->streaming) {
        return ENUMA_CAM_ERR_STATE;
    }
    return sm8250_rdi_pipe_handle_irq(cam->rdi_pipe, now_ns);
}

int enuma_cam_h6isp_dequeue_frame(struct enuma_camera_dev *cam,
                                  struct enuma_h6isp_frame_desc *out_desc) {
    if (cam == NULL || out_desc == NULL || !cam->powered) {
        return ENUMA_CAM_ERR_INVAL;
    }
    struct sm8250_rdi_frame rf;
    int rc = sm8250_rdi_ring_dequeue(cam->rdi_pipe, &rf);
    if (rc == CAMSS_ERR_AGAIN) {
        return ENUMA_CAM_ERR_AGAIN;
    }
    if (rc != CAMSS_OK) {
        return ENUMA_CAM_ERR_STATE;
    }

    out_desc->slot_index = rf.slot_index;
    out_desc->camera_id = cam->board->id;
    out_desc->sensor_model = cam->model;
    out_desc->sequence = rf.sequence;
    out_desc->timestamp_ns = rf.timestamp_ns;
    out_desc->iova = rf.iova;
    out_desc->size_bytes = rf.size_bytes;
    out_desc->width = rf.width;
    out_desc->height = rf.height;
    out_desc->stride_bytes = rf.stride_bytes;
    out_desc->pixel_format = ENUMA_H6ISP_PIXFMT_RAW10;
    out_desc->exposure_lines = cam->exposure_lines;
    out_desc->analog_gain_q8 = cam->analog_gain_q8;
    return ENUMA_CAM_OK;
}

int enuma_cam_h6isp_requeue_frame(struct enuma_camera_dev *cam, uint8_t slot_index) {
    if (cam == NULL || !cam->powered) {
        return ENUMA_CAM_ERR_INVAL;
    }
    int rc = sm8250_rdi_ring_requeue(cam->rdi_pipe, slot_index);
    return (rc == CAMSS_OK) ? ENUMA_CAM_OK : ENUMA_CAM_ERR_STATE;
}
