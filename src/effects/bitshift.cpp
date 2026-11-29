#include "effects/bitshift.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace functional_fx_suite::effects::bitshift
{
    enum class p : std::uint8_t
    {
        bits,
        rotate,
        xor_bits,
        bit_mask,
        channel_spread,
        amount,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr int MAX_BITS = 16;
    static constexpr double ALL_BITS = (1 << MAX_BITS) - 1;

    // each channel becomes a whole number of Bits bits; Xor and Bit Mask are bit patterns, cut to Bits
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "bits", "Bits").value(8).range(1, MAX_BITS).slider(2, MAX_BITS).digits(0),
        param::scalar(2, "rotate", "Rotate").value(1).range(-MAX_BITS, MAX_BITS).slider(-8, 8).digits(0),
        param::scalar(3, "xor_bits", "Xor").value(0).range(0, ALL_BITS).slider(0, 255).digits(0),
        param::scalar(4, "bit_mask", "Bit Mask").value(ALL_BITS).range(0, ALL_BITS).slider(0, 255).digits(0),
        param::scalar(5, "channel_spread", "Channel Spread")
            .value(0)
            .range(-MAX_BITS, MAX_BITS)
            .slider(-4, 4)
            .digits(0),
        param::scalar(6, "amount", "Amount").value(1).range(0, 1),
        param::choice(7, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(8, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(9, "invert_mask", "Invert Mask"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const int bits = v.whole(p::bits);
        const std::uint32_t top = (1U << bits) - 1U;
        const auto max = static_cast<float>(top);
        const auto xor_bits = static_cast<std::uint32_t>(v.whole(p::xor_bits)) & top;
        const auto keep = static_cast<std::uint32_t>(v.whole(p::bit_mask)) & top;
        const int rotate = v.whole(p::rotate);
        const int spread = v.whole(p::channel_spread);
        const auto amount = v.scalar_f(p::amount);
        // rotation within the channel's bits, so the bits that fall off one end come back at the other
        const auto rotl = [&](std::uint32_t q, int by) {
            const int r = ((by % bits) + bits) % bits;
            return r == 0 ? q : ((q << r) | (q >> (bits - r))) & top;
        };

        const core::image& src = args.src;
        const core::image& dst = args.dst;
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (!src.bounds.contains(x, y))
            {
                std::fill_n(d, 4, 0.0f);
                return;
            }
            const float* s = src.at(x, y);
            const float a = s[3];
            const float inv = a > 0.0f ? 1.0f / a : 0.0f;
            for (int c = 0; c < 3; ++c)
            {
                const float straight = s[c] * inv;
                auto q = static_cast<std::uint32_t>(std::lround(std::clamp(straight, 0.0f, 1.0f) * max));
                q = rotl(q ^ xor_bits, rotate + (c * spread)) & keep;
                d[c] = core::color::lerp(straight, static_cast<float>(q) / max, amount) * a;
            }
            d[3] = a;
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_bitshift",
            .name = "f_bitshift",
            .category = "Functional Stylize",
            .description = "Scrambles the bits of each color value, for harsh digital banding and false colors.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = false,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::bitshift
