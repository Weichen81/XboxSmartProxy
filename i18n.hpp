#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <string>

namespace xsp {

enum class UiLang : int {
    Zh = 0,
    En = 1
};

class I18n {
public:
    static I18n& instance() {
        static I18n inst;
        return inst;
    }

    static UiLang detect_system_lang() {
        LANGID lid = GetUserDefaultUILanguage();
        return (PRIMARYLANGID(lid) == LANG_CHINESE) ? UiLang::Zh : UiLang::En;
    }

    void init_from_config(const std::string& cfg_lang) {
        std::string s = cfg_lang;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (s == "zh" || s == "zh-cn" || s == "cn") {
            lang_.store(UiLang::Zh, std::memory_order_relaxed);
        } else if (s == "en" || s == "en-us") {
            lang_.store(UiLang::En, std::memory_order_relaxed);
        } else {
            lang_.store(detect_system_lang(), std::memory_order_relaxed);
        }
    }

    UiLang lang() const { return lang_.load(std::memory_order_relaxed); }
    bool is_en() const { return lang() == UiLang::En; }

    void set_lang(UiLang l) { lang_.store(l, std::memory_order_relaxed); }
    void toggle() { set_lang(is_en() ? UiLang::Zh : UiLang::En); }

    std::string lang_code() const { return is_en() ? "en" : "zh"; }

    const wchar_t* w(const wchar_t* zh, const wchar_t* en) const {
        return is_en() ? en : zh;
    }

    const char* s(const char* zh, const char* en) const {
        return is_en() ? en : zh;
    }

private:
    std::atomic<UiLang> lang_{detect_system_lang()};
};

inline const wchar_t* TRW(const wchar_t* zh, const wchar_t* en) {
    return I18n::instance().w(zh, en);
}

inline const char* TRS(const char* zh, const char* en) {
    return I18n::instance().s(zh, en);
}

} // namespace xsp
