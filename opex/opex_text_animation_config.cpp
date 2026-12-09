#include "opex/opex_text_animation_config.h"

#include <rpl/event_stream.h>

namespace Opex {
namespace {

TextAnimationConfig &MutableConfig() {
	static auto instance = TextAnimationConfig();
	return instance;
}

rpl::event_stream<> &ChangesStream() {
	static auto stream = rpl::event_stream<>();
	return stream;
}

} // namespace

const TextAnimationConfig &GetTextAnimationConfig() {
	return MutableConfig();
}

void SetTextAnimationConfig(const TextAnimationConfig &config) {
	auto &current = MutableConfig();
	if (current == config) {
		return;
	}
	current = config;
	ChangesStream().fire({});
}

rpl::producer<> TextAnimationConfigChanges() {
	return ChangesStream().events();
}

} // namespace Opex
