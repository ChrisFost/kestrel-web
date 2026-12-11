// Library applets the games start through APT (software keyboard, error display, ...), answered in C++.
#include "services.h"
#include <cstring>

namespace n3ds {

void apt_deliver_param(System& sys, uint32_t sender, uint32_t command, const std::vector<uint8_t>& data, KRef h);

void System::run_applet(uint32_t appid, const std::vector<uint8_t>& data, KRef h) {
    std::vector<uint8_t> out = data;
    if (appid == 0x401 && h && h->type == KType::SharedMem) {
        // Software keyboard: the config block is the parameter buffer; text goes to the shared memory block.
        auto sm = std::static_pointer_cast<KSharedMem>(h);
        std::u16string text;
        for (char c : applet_text.empty() ? std::string("Kestrel") : applet_text) text += (char16_t)c;
        applet_text.clear();
        uint8_t* mem = sm->host ? sm->host : phys_ptr(sm->paddr);
        if (mem && out.size() >= 0x400) {
            // SwkbdState: text_offset @0x...; we write UTF-16 text at the start of the shared block
            std::memcpy(mem, text.data(), text.size() * 2);
            mem[text.size() * 2] = 0; mem[text.size() * 2 + 1] = 0;
            uint32_t len = (uint32_t)text.size();
            // result fields (offsets from the system keyboard's config layout)
            uint32_t result = 2;  // SWKBD_D1_CLICK1 ("OK" on a two-button keyboard)
            std::memcpy(out.data() + swkbd_off_result, &result, 4);
            std::memcpy(out.data() + swkbd_off_text_offset, "\0\0\0\0", 4);
            std::memcpy(out.data() + swkbd_off_text_length, &len, 4);
        }
        log("swkbd: answered \"%s\"", std::string(text.begin(), text.end()).c_str());
    }
    // the applet closes: the application is woken with the (updated) parameter block
    apt_deliver_param(*this, appid, 0xA /*WakeupByExit*/, out, nullptr);
}

} // namespace n3ds
