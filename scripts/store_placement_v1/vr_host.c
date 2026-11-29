/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Directly compile the pinned VerifiedRoot host crypto adapter, unchanged.
 * The XNU adapter supplies the same struct vr_crypto (not built in phase 1).
 */
#include "openssl_provider.c"

int enu_host_signature(const uint8_t key[VR_KEY_BYTES], const uint8_t *body,
                       size_t size, const uint8_t signature[VR_SIGNATURE_BYTES])
{
    uint8_t digest[32];
    return provider.sha256(body, size, digest) &&
           provider.rsa3072_sha256(key, digest, signature);
}
