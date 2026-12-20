// locale.hpp - locale identifiers, fallback resolution and active-locale state.
//
// Default fallback order (faithful default is ja-JP; pt-BR is our project
// target): pt-BR -> en-US -> ja-JP, configurable through set_fallback_order().
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace wach::i18n {

inline constexpr std::string_view kLocaleJaJp = "ja-JP";
inline constexpr std::string_view kLocaleEnUs = "en-US";
inline constexpr std::string_view kLocalePtBr = "pt-BR";

bool is_supported_locale(std::string_view locale);

// Fallback chain using the default order (pt-BR, en-US, ja-JP). For example:
//   pt-BR -> [pt-BR, en-US, ja-JP]
//   en-US -> [en-US, ja-JP]
//   ja-JP -> [ja-JP]
//   fr-FR -> [fr-FR, pt-BR, en-US, ja-JP]
std::vector<std::string> fallback_chain(std::string_view requested);

// First locale of fallback_chain(requested) present in *available*, or "" if none.
std::string resolve_locale(std::string_view requested, const std::vector<std::string>& available);

class LocaleManager {
public:
    LocaleManager();

    void set_available(std::vector<std::string> locales);
    void set_fallback_order(std::vector<std::string> order);
    // Selects the first available locale in the chain for *requested*.
    // Returns false when no locale could be selected (active() stays empty).
    bool select(std::string_view requested);

    const std::string& requested() const { return requested_; }
    const std::string& active() const { return active_; }
    bool fallback_used() const { return fallback_used_; }
    const std::vector<std::string>& chain() const { return chain_; }

private:
    std::vector<std::string> available_;
    std::vector<std::string> order_;
    std::string requested_;
    std::string active_;
    std::vector<std::string> chain_;
    bool fallback_used_ = false;
};

}  // namespace wach::i18n
