// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno A650 Stage 2 kernel bridge for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC):
// loads IOGPUFamily, runs the late-globalized AGXAccelerator static initializer
// (subclassing original IOAcceleratorES), and publishes AGXAccelerator with
// MetalPluginName and NativeSandboxGrantProcess properties.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <stdint.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void enuma_adreno_accelerator_static_init(void)
    __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp");
extern "C" IOService *native_adreno_accelerator_allocate(void);
extern "C" unsigned native_adreno_accelerator_instance_size(void);

extern "C" volatile uint32_t native_gpu_dcvs[15] = {0};
extern "C" volatile uint32_t native_adreno_submit_phase[8] = {0};

extern "C" unsigned int native_pmap_user_mappings(
    ppnum_t pn, void **pmaps, uint64_t *vas, char *names)
{
    (void)pn;
    (void)pmaps;
    (void)vas;
    (void)names;
    return 0u;
}

extern "C" int boot_log_export_put(
    uint32_t generation, uint32_t total, uint32_t offset,
    const void *data, uint32_t size)
{
    (void)generation;
    (void)total;
    (void)offset;
    (void)data;
    (void)size;
    return -1;
}

extern "C" uint32_t enuma_gpu_accelerator_publish(void)
{
    static uint32_t published_rc = 0u;
    if (published_rc == 1u)
        return 1u;

    const kern_return_t kext_rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    const OSSymbol *base_name = OSSymbol::withCString("IOAcceleratorES");
    const OSMetaClass *base_meta =
        base_name ? OSMetaClass::getMetaClassWithName(base_name) : nullptr;
    const unsigned base_size = base_meta ? base_meta->getClassSize() : 0u;
    OSSafeReleaseNULL(base_name);
    if (base_size != 136u) {
        printf("enuma gpu: IOGPUFamily load=0x%x IOAcceleratorES size=%u (expected 136)\n",
               static_cast<unsigned>(kext_rc), base_size);
        return 0xE1u;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("enuma gpu: preModLoad failed for AGXAccelerator\n");
        return 0xE2u;
    }
    enuma_adreno_accelerator_static_init();
    const kern_return_t post_rc = OSMetaClass::postModLoad(handle);
    if (post_rc != KERN_SUCCESS) {
        printf("enuma gpu: postModLoad failed for AGXAccelerator: 0x%x\n",
               static_cast<unsigned>(post_rc));
        return 0xE3u;
    }

    IOService *platform = IOService::getPlatform();
    IOService *accel = native_adreno_accelerator_allocate();
    const bool valid = accel && accel->metaCast("IOAcceleratorES") && accel->init();
    const bool attached = valid && platform && accel->attach(platform);
    if (!attached) {
        printf("enuma gpu: AGXAccelerator init=%d attach=%d\n", valid ? 1 : 0, attached ? 1 : 0);
        if (accel)
            accel->release();
        return 0xE4u;
    }

    const bool p_plugin = accel->setProperty("MetalPluginName", "NativeAdrenoMetal");
    const bool p_class = accel->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
    const bool p_debug = accel->setProperty("NativeTurnipDebug", "nocb");
    const bool p_withhold = accel->setProperty("NativeMetalWithhold", "apple-families");
    const bool p_grant = accel->setProperty(
        "NativeSandboxGrantProcess",
        "backboardd,SpringBoard,InputUI,MobileSafari,com.apple.WebKit.WebContent,com.apple.WebKit.GPU,"
        "iconservicesagent,Preferences,chronod,MTLCompilerServi,UserEventAgent,CARenderServer,"
        "Spotlight,PhotosUIService,MobileNotes,MobileSlideShow,"
        "PosterBoard,CollectionsPoster,LegacyPoster,AegirPoster,PhotosPosterProvider,"
        "GradientPosterExtension,EmojiPosterExtension,PridePosterExtension,"
        "UnityPosterExtension,ExtragalacticPoster,"
        "WidgetRenderer_Default,WidgetRenderer_System,"
        "WidgetRenderer_D,WidgetRenderer_S,"
        "WeatherWidget,CalendarWidgetExtension,CalendarWidgetEx,ClockWidget,ClockWidgetExtension,"
        "NotesWidget,PhotosWidget,FilesWidget,BatteriesWidget,TipsWidget,StocksWidget,"
        "SiriSuggestionsWidget,SiriSuggestions,FitnessWidget,"
        "NewsToday2,RemindersWidgetExtension,RemindersWidget,ShortcutsWidgetExtension,ShortcutsWidget,"
        "ContactsWidget");
    (void)accel->setProperty(
        "NativeSandboxGrantEntitlement",
        "com.apple.security.ts.opengl-or-metal,com.apple.posterkit.provider");
    accel->registerService();
    published_rc = 1u;
    printf("enuma gpu: AGXAccelerator published size=%u plugin=%d class=%d dbg=%d wh=%d grant=%d\n",
           native_adreno_accelerator_instance_size(), p_plugin ? 1 : 0, p_class ? 1 : 0,
           p_debug ? 1 : 0, p_withhold ? 1 : 0, p_grant ? 1 : 0);
    return 1u;
}
