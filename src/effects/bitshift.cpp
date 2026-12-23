#include "effects/bitshift.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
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
        // rotation within the channel's bits, so the bits that fall off one end come back at the other: up by `left`
        // and down by the rest, which is all of them when nothing turns
        std::array<std::uint32_t, 3> left{};
        for (int c = 0; c < 3; ++c)
        {
            left[c] = static_cast<std::uint32_t>((((rotate + (c * spread)) % bits) + bits) % bits);
        }
        const core::image& src = args.src;
        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, src.bounds);
        core::rows::each(in, [&](int y) {
            const float* s = src.at(in.x0, y);
            float* d = dst.at(in.x0, y);
            const float inv_max = 1.0f / max;
            // blended from the value as it is, so Amount 0 passes it through to the last bit
            const auto turn = [&](float value, float a, float inv, std::uint32_t up) {
                const float straight = value * inv;
                const auto q = static_cast<std::uint32_t>(
                    static_cast<std::int32_t>((std::clamp(straight, 0.0f, 1.0f) * max) + 0.5f));
                const std::uint32_t x = q ^ xor_bits;
                const std::uint32_t turned = ((x << up) | (x >> (static_cast<std::uint32_t>(bits) - up))) & keep;
                return core::color::lerp(a > 0.0f ? value : 0.0f,
                                         static_cast<float>(static_cast<std::int32_t>(turned)) * inv_max * a, amount);
            };
            for (std::ptrdiff_t x = 0; x < static_cast<std::ptrdiff_t>(in.width()) * 4; x += 4)
            {
                const float a = s[x + 3];
                const float inv = a > 0.0f ? 1.0f / a : 0.0f;
                d[x] = turn(s[x], a, inv, left[0]);
                d[x + 1] = turn(s[x + 1], a, inv, left[1]);
                d[x + 2] = turn(s[x + 2], a, inv, left[2]);
                d[x + 3] = a;
            }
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
