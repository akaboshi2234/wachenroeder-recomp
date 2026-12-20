#include "i18n/locale.hpp"

namespace wach::i18n {

namespace {

bool contains(const std::vector<std::string>& list, std::string_view value) {
    for (const std::string& item : list) {
        if (item == value) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> build_chain(std::string_view requested, const std::vector<std::string>& order) {
    std::vector<std::string> chain;
    if (requested.empty()) {
        return chain;
    }
    chain.emplace_back(requested);
    // If the requested locale is part of the configured order, fall back only
    // through the locales listed after it (so a locale at the end of the
    // order, e.g. ja-JP, has no fallback); otherwise append the whole order.
    std::size_t start = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (order[i] == requested) {
            start = i + 1;
            break;
        }
    }
    for (std::size_t i = start; i < order.size(); ++i) {
        if (!contains(chain, order[i])) {
            chain.push_back(order[i]);
        }
    }
    return chain;
}

std::vector<std::string> default_order() { return {"pt-BR", "en-US", "ja-JP"}; }

}  // namespace

bool is_supported_locale(std::string_view locale) {
    return locale == kLocaleJaJp || locale == kLocaleEnUs || locale == kLocalePtBr;
}

std::vector<std::string> fallback_chain(std::string_view requested) {
    return build_chain(requested, default_order());
}

std::string resolve_locale(std::string_view requested, const std::vector<std::string>& available) {
    for (const std::string& candidate : fallback_chain(requested)) {
        if (contains(available, candidate)) {
            return candidate;
        }
    }
    return {};
}

LocaleManager::LocaleManager() : available_({"ja-JP", "en-US", "pt-BR"}), order_(default_order()) {}

void LocaleManager::set_available(std::vector<std::string> locales) { available_ = std::move(locales); }

void LocaleManager::set_fallback_order(std::vector<std::string> order) { order_ = std::move(order); }

bool LocaleManager::select(std::string_view requested) {
    requested_ = std::string(requested);
    chain_ = build_chain(requested, order_);
    active_.clear();
    fallback_used_ = false;
    for (const std::string& candidate : chain_) {
        if (contains(available_, candidate)) {
            active_ = candidate;
            fallback_used_ = active_ != requested_;
            return true;
        }
    }
    return false;
}

}  // namespace wach::i18n
