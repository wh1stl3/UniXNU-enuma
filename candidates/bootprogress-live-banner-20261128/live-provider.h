/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_PROVIDER_H
#define ENUMA_LIVE_PROVIDER_H
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOWorkLoop.h>

/* The only client is NativeLegacyDisplay. IOService::actionStop runs on
 * the provider's virtual getWorkLoop(), so return the same object that
 * the donor framebuffer family already uses. Set once, before attach. */
class EnumaLiveNub final : public IOPlatformDevice {
	OSDeclareDefaultStructors(EnumaLiveNub)
	IOWorkLoop *shared = nullptr;
 public:
	void bind(IOWorkLoop &loop) {
		loop.retain();
		shared = &loop;
	}
	IOWorkLoop *getWorkLoop() const override { return shared; }
	void free() override {
		OSSafeReleaseNULL(shared);
		IOPlatformDevice::free();
	}
};
OSDefineMetaClassAndStructors(EnumaLiveNub, IOPlatformDevice)
#endif
