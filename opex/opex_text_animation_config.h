#pragma once

#include <rpl/producer.h>

namespace Opex {

enum class TextAnimEasing : int {
	Soft = 0,
	Linear = 1,
	Smooth = 2,
	Overshoot = 3,
	Elastic = 4,
	Bounce = 5,
	Count = 6,
};

enum class CaretShape : int {
	Normal = 0,
	Thin = 1,
	Bold = 2,
	Block = 3,
	Underline = 4,
	Count = 5,
};

enum class CaretColorMode : int {
	Theme = 0,
	Accent = 1,
	Rainbow = 2,
	Count = 3,
};

enum class TextAnimScope : int {
	All = 0,
	Message = 1,
	Count = 2,
};

enum class ParticleStyle : int {
	Dust = 0,
	Snow = 1,
	Sakura = 2,
	Letters = 3,
	Fall = 4,
	Count = 5,
};

struct TextAnimationConfig {
	bool enabled = true;
	int scope = int(TextAnimScope::All);
	int durationMs = 300;
	int easing = int(TextAnimEasing::Soft);
	bool blur = true;
	bool slide = true;
	bool scale = false;
	bool rotate = false;
	bool ghosts = true;
	bool particles = true;
	int particleStyle = int(ParticleStyle::Dust);
	int particleAmount = 5;
	bool cursorEnabled = true;
	int cursorPace = 25;
	int cursorShape = int(CaretShape::Normal);
	int cursorColor = int(CaretColorMode::Theme);
	bool cursorBlink = true;
	bool cursorLiquid = false;
	bool cursorTrail = false;
	bool liquidSelection = true;

	friend inline bool operator==(
		const TextAnimationConfig &,
		const TextAnimationConfig &) = default;
};

inline constexpr int kTextAnimSpeedPresetsMs[4] = { 180, 300, 450, 650 };
inline constexpr int kParticleAmountPresets[4] = { 3, 5, 8, 12 };
inline constexpr int kCursorPacePresets[4] = { 12, 25, 45, 70 };
inline constexpr auto kPreviewPropertyName = "opex_text_anim_preview";
inline constexpr auto kComposePropertyName = "opex_text_anim_compose";

[[nodiscard]] const TextAnimationConfig &GetTextAnimationConfig();
void SetTextAnimationConfig(const TextAnimationConfig &config);
[[nodiscard]] rpl::producer<> TextAnimationConfigChanges();

} // namespace Opex
