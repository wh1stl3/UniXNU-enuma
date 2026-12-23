/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_BT_TRANSPORT_H
#define ENUMA_BT_TRANSPORT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct enuma_bt_transport_ops {
    void *context;
    void (*wake)(void *);
    /* Queue power transition on the UART worker; never call back inline. */
    int (*power)(void *, bool);
};

/* Native stack activity: [0]=power reqs, [1]=boot-state reads, [2]=ctl connects, [3]=channel reqs. */
extern volatile uint32_t enuma_bt_transport_activity[4];
extern volatile uint64_t enuma_bt_transport_kicks[2];

int enuma_bt_transport_init(const struct enuma_bt_transport_ops *ops);
void enuma_bt_transport_boot_result(int error, const char *firmware, uint32_t baud);
void enuma_bt_transport_power_result(bool enabled, int error, const char *firmware, uint32_t baud);
uint32_t enuma_bt_transport_receive(const uint8_t *data, uint32_t len);
uint32_t enuma_bt_transport_tx_pending(void);
uint32_t enuma_bt_transport_tx_take(uint8_t *data, uint32_t max);
bool enuma_bt_transport_active(void);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_BT_TRANSPORT_H */
