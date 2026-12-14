// agentdotool-ime-bypass — a Hyprland plugin that sends agentdotool's virtual-keyboard events straight to
// the focused window instead of through the input method's keyboard grab.
// SPDX-License-Identifier: MIT
//
// Why: with an input method such as fcitx5 running, Hyprland routes every keyboard that is
// not the IME's own through the IME grab. fcitx5 releases and re-takes that grab on every
// focus change, and keys that arrive during the handover are sent to the grab being
// released and discarded. agentdotool sends a paste chord within a millisecond of raising a window,
// so roughly a third of such pastes were lost (agentdotool reports each one as `not pasted`).
//
// How: for the length of one event from agentdotool's keyboard, the input-method relay is emptied,
// so CInputManager::onKeyboardKey/onKeyboardMod see no IME and take the seat path.
// Everything else is unchanged: Hyprland keybinds still apply to agentdotool's keys, and every
// other keyboard (yours included) still goes through the input method.
//
// Built against the installed Hyprland headers; Hyprland refuses to load it against any
// other build. See README.md.

#include <src/plugins/PluginAPI.hpp>
#include <src/managers/input/InputManager.hpp>
#include <src/protocols/InputMethodV2.hpp>
#include <src/devices/IKeyboard.hpp>

#include <stdexcept>
#include <string>

static HANDLE         PHANDLE   = nullptr;
static CFunctionHook* g_keyHook = nullptr;
static CFunctionHook* g_modHook = nullptr;

// agentdotool's virtual keyboard is named after its process: "hl-virtual-keyboard-" + "agentdotool".
static const std::string AGENTDOTOOL_KEYBOARD = "hl-virtual-keyboard-agentdotool";

static bool isAgentdotool(const SP<IKeyboard>& kb) {
    return kb && kb->isVirtual() && kb->m_deviceName == AGENTDOTOOL_KEYBOARD;
}

// Holds the relay's input method aside for one call and always puts it back.
class CDetachIME {
  public:
    explicit CDetachIME(bool active) : m_active(active) {
        if (!m_active)
            return;
        m_saved                                     = g_pInputManager->m_relay.m_inputMethod;
        g_pInputManager->m_relay.m_inputMethod = {};
    }
    ~CDetachIME() {
        if (m_active)
            g_pInputManager->m_relay.m_inputMethod = m_saved;
    }

  private:
    bool               m_active = false;
    WP<CInputMethodV2> m_saved;
};

using origKeyFn = void (*)(CInputManager*, const IKeyboard::SKeyEvent&, SP<IKeyboard>);
using origModFn = void (*)(CInputManager*, SP<IKeyboard>);

static void hkOnKeyboardKey(CInputManager* self, const IKeyboard::SKeyEvent& event, SP<IKeyboard> kb) {
    CDetachIME detach(isAgentdotool(kb));
    reinterpret_cast<origKeyFn>(g_keyHook->m_original)(self, event, kb);
}

static void hkOnKeyboardMod(CInputManager* self, SP<IKeyboard> kb) {
    CDetachIME detach(isAgentdotool(kb));
    reinterpret_cast<origModFn>(g_modHook->m_original)(self, kb);
}

static void* findMember(const std::string& name, const std::string& qualified) {
    for (const auto& m : HyprlandAPI::findFunctionsByName(PHANDLE, name)) {
        if (m.demangled.find(qualified) != std::string::npos)
            return m.address;
    }
    return nullptr;
}

static void fail(const std::string& why) {
    HyprlandAPI::addNotification(PHANDLE, "[agentdotool-ime-bypass] " + why, CHyprColor{1.0, 0.2, 0.2, 1.0}, 8000);
    throw std::runtime_error("[agentdotool-ime-bypass] " + why);
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != std::string{__hyprland_api_get_client_hash()})
        fail("built for a different Hyprland; rebuild it with plugin.sh load");

    void* key = findMember("onKeyboardKey", "CInputManager::onKeyboardKey");
    void* mod = findMember("onKeyboardMod", "CInputManager::onKeyboardMod");
    if (!key || !mod)
        fail("could not find CInputManager::onKeyboardKey/onKeyboardMod in this Hyprland");

    g_keyHook = HyprlandAPI::createFunctionHook(handle, key, reinterpret_cast<void*>(&hkOnKeyboardKey));
    g_modHook = HyprlandAPI::createFunctionHook(handle, mod, reinterpret_cast<void*>(&hkOnKeyboardMod));
    if (!g_keyHook || !g_modHook || !g_keyHook->hook() || !g_modHook->hook())
        fail("could not hook the keyboard handlers");

    return {"agentdotool-ime-bypass", "Sends agentdotool's virtual keyboard straight to the focused window, past the input-method grab", "agentdotool", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    // Hyprland removes this plugin's hooks itself on unload (CPluginSystem::unloadPlugin).
}
