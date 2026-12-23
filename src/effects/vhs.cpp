#include "effects/vhs.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/damage.hpp"
#include "core/mask.hpp"
#include "core/memory.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

namespace functional_fx_suite::effects::vhs
{
    enum class p : std::uint8_t
    {
        tape_grade,
        picture_group,
        luma_softness,
        sharpen,
        sharpen_width,
        chroma_softness,
        chroma_shift_x,
        chroma_shift_y,
        chroma_wobble,
        saturation,
        black_level,
        hue_shift,
        picture_group_end,
        noise_group,
        luma_noise,
        chroma_noise,
        noise_size,
        color_phase_noise,
        dropouts,
        dropout_length,
        noise_group_end,
        transport_group,
        tracking,
        tracking_height,
        tracking_speed,
        wobble,
        wobble_speed,
        line_jitter,
        vertical_jitter,
        transport_group_end,
        head_switch_group,
        head_switch,
        head_switch_height,
        head_switch_noise,
        head_switch_group_end,
        crease_group,
        crease,
        crease_height,
        crease_speed,
        crease_group_end,
        lines_group,
        lines,
        scanlines,
        field_offset,
        lines_group_end,
        osd_group,
        osd_status,
        osd_speed,
        osd_counter,
        counter_start,
        osd_size,
        osd_color,
        osd_blink,
        osd_shadow,
        osd_on_tape,
        osd_group_end,
        seed,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    // popup order of "Tape Grade"
    enum class grade : std::uint8_t
    {
        neutral,
        home,
        worn,
        pro
    };

    // popup order of "Status"
    enum class status : std::uint8_t
    {
        off,
        play,
        pause,
        stop,
        record,
        rewind,
        fast_forward
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // distances, shifts, softness and the OSD size are in frame widths; Lines counts scan lines over the picture
    // height; Hue Shift and Color Phase Noise are in turns; speeds are picture heights per second, except Wobble
    // Speed, which is noise cycles per second; Counter Start is in seconds
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "tape_grade", "Tape Grade", "Neutral|Home Tape|Worn Tape|Pro Tape").value(1),
        param::group(2, "picture_group", "Picture"),
        param::scalar(3, "luma_softness", "Luma Softness").value(0.012).range(0, UNBOUNDED).slider(0, 0.05).digits(4),
        param::scalar(4, "sharpen", "Sharpen").value(0.3).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(5, "sharpen_width", "Sharpen Width").value(0.01).range(0, UNBOUNDED).slider(0, 0.05).digits(4),
        param::scalar(6, "chroma_softness", "Chroma Softness").value(0.12).range(0, UNBOUNDED).slider(0, 0.3),
        param::scalar(7, "chroma_shift_x", "Chroma Shift X")
            .value(0.009)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-0.02, 0.02)
            .digits(4),
        param::scalar(8, "chroma_shift_y", "Chroma Shift Y")
            .value(-0.002)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-0.02, 0.02)
            .digits(4),
        param::scalar(9, "chroma_wobble", "Chroma Wobble").value(0.001).range(0, UNBOUNDED).slider(0, 0.01).digits(4),
        param::scalar(10, "saturation", "Saturation").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(11, "black_level", "Black Level").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-0.2, 0.3),
        param::scalar(12, "hue_shift", "Hue Shift").value(0).range(-0.5, 0.5),
        param::group_end(13, "picture_group_end"),
        param::group(14, "noise_group", "Noise"),
        param::scalar(15, "luma_noise", "Luma Noise").value(0.015).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(16, "chroma_noise", "Chroma Noise").value(0.02).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(17, "noise_size", "Noise Size")
            .value(0.004)
            .range(0.0001, UNBOUNDED)
            .slider(0.001, 0.03)
            .digits(4),
        param::scalar(18, "color_phase_noise", "Color Phase Noise").value(0.02).range(0, UNBOUNDED).slider(0, 0.2),
        param::scalar(19, "dropouts", "Dropouts").value(0.0005).range(0, 1).slider(0, 0.05).digits(4),
        param::scalar(20, "dropout_length", "Dropout Length").value(0.04).range(0, UNBOUNDED).slider(0, 0.3),
        param::group_end(21, "noise_group_end"),
        param::group(22, "transport_group", "Tracking"),
        param::scalar(23, "tracking", "Tracking Error").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(24, "tracking_height", "Tracking Height").value(0.06).range(0, UNBOUNDED).slider(0, 0.3),
        param::scalar(25, "tracking_speed", "Tracking Speed").value(0.15).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(26, "wobble", "Wobble").value(0.002).range(0, UNBOUNDED).slider(0, 0.02).digits(4),
        param::scalar(27, "wobble_speed", "Wobble Speed").value(1.5).range(0, UNBOUNDED).slider(0, 10),
        param::scalar(28, "line_jitter", "Line Jitter").value(0.0005).range(0, UNBOUNDED).slider(0, 0.005).digits(4),
        param::scalar(29, "vertical_jitter", "Vertical Jitter").value(0).range(0, UNBOUNDED).slider(0, 4),
        param::group_end(30, "transport_group_end"),
        param::group(31, "head_switch_group", "Head Switching"),
        param::scalar(32, "head_switch", "Head Switch Shift")
            .value(0.015)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(0, 0.05)
            .digits(4),
        param::scalar(33, "head_switch_height", "Head Switch Height")
            .value(0.012)
            .range(0, UNBOUNDED)
            .slider(0, 0.05)
            .digits(4),
        param::scalar(34, "head_switch_noise", "Head Switch Noise").value(0.4).range(0, UNBOUNDED).slider(0, 1),
        param::group_end(35, "head_switch_group_end"),
        param::group(36, "crease_group", "Tape Crease"),
        param::scalar(37, "crease", "Crease Chance").value(0.1).range(0, 1),
        param::scalar(38, "crease_height", "Crease Height").value(0.04).range(0, UNBOUNDED).slider(0, 0.2),
        param::scalar(39, "crease_speed", "Crease Speed").value(1.5).range(-UNBOUNDED, UNBOUNDED).slider(0, 4),
        param::group_end(40, "crease_group_end"),
        param::group(41, "lines_group", "Lines"),
        param::scalar(42, "lines", "Lines").value(480).range(1, UNBOUNDED).slider(120, 1080).digits(0),
        param::scalar(43, "scanlines", "Scanlines").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(44, "field_offset", "Field Offset").value(0.0006).range(0, UNBOUNDED).slider(0, 0.005).digits(4),
        param::group_end(45, "lines_group_end"),
        param::group(46, "osd_group", "On-Screen Display"),
        param::choice(47, "osd_status", "Status", "Off|Play|Pause|Stop|Record|Rewind|Fast Forward"),
        param::choice(48, "osd_speed", "Tape Speed", "Off|SP|LP|EP"),
        param::toggle(49, "osd_counter", "Counter"),
        param::scalar(50, "counter_start", "Counter Start").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 3600),
        param::scalar(51, "osd_size", "Text Size").value(0.03).range(0, UNBOUNDED).slider(0.01, 0.08),
        param::color(52, "osd_color", "Text Color").value({1, 1, 1}),
        param::toggle(53, "osd_blink", "Blink").value(1),
        param::toggle(54, "osd_shadow", "Text Shadow").value(1),
        param::toggle(55, "osd_on_tape", "Text On Tape"),
        param::group_end(56, "osd_group_end"),
        param::scalar(57, "seed", "Seed").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::choice(58, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(59, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(60, "invert_mask", "Invert Mask"),
    };

    static constexpr double TAU = 2.0 * std::numbers::pi;

    // BT.601 luma and scaled color differences; to_rgb is the exact inverse, so a clean pass returns the source
    static constexpr double KR = 0.299;
    static constexpr double KB = 0.114;
    static constexpr double KG = 1.0 - KR - KB;
    static constexpr double U_SCALE = 0.492;
    static constexpr double V_SCALE = 0.877;

    struct yuv
    {
        float y = 0;
        float u = 0;
        float v = 0;
    };

    FFX_INLINE static yuv to_yuv(const float* c)
    {
        const float y =
            (static_cast<float>(KR) * c[0]) + (static_cast<float>(KG) * c[1]) + (static_cast<float>(KB) * c[2]);
        return {y, static_cast<float>(U_SCALE) * (c[2] - y), static_cast<float>(V_SCALE) * (c[0] - y)};
    }

    FFX_INLINE static core::color::rgb to_rgb(const yuv& c)
    {
        const float r = c.y + (c.v * static_cast<float>(1.0 / V_SCALE));
        const float b = c.y + (c.u * static_cast<float>(1.0 / U_SCALE));
        const float g =
            (c.y - (static_cast<float>(KR) * r) - (static_cast<float>(KB) * b)) * static_cast<float>(1.0 / KG);
        return {r, g, b};
    }

    // the tape grades: a lift, a gain, a soft knee on the highlights, a saturation scale, a hue turn and a color
    // cast added to U and V
    struct grade_spec
    {
        double lift = 0;
        double gain = 1;
        double knee = 1; // 1 is off
        double saturation = 1;
        double hue = 0;
        double u_cast = 0;
        double v_cast = 0;
    };

    static grade_spec grade_of(int choice)
    {
        switch (static_cast<grade>(choice))
        {
        case grade::home:
            return {.lift = 0.13, .gain = 0.62, .knee = 0.75, .saturation = 0.62, .u_cast = 0.012, .v_cast = -0.006};
        case grade::worn:
            return {.lift = 0.13, .gain = 0.65, .knee = 0.65, .saturation = 0.45, .hue = 0.035, .u_cast = -0.01};
        case grade::pro:
            return {.lift = 0.04, .gain = 0.9, .knee = 0.85, .saturation = 0.85};
        case grade::neutral:
            break;
        }
        return {};
    }

    // values above the knee bend toward knee + (1 - knee), so highlights flatten instead of clipping
    FFX_INLINE static float roll_off(float y, float knee)
    {
        const float room = 1.0f - knee;
        const float over = std::max(y - knee, 0.0f);
        const float bent = room > 0.0f ? knee + ((over * room) / (room + over)) : y;
        return y <= knee ? y : bent;
    }

    // 1 at the centre of a band, smoothly 0 at half its height and beyond
    static double bump(double distance, double half)
    {
        if (half <= 0.0)
        {
            return 0.0;
        }
        const double d = std::abs(distance) / half;
        if (d >= 1.0)
        {
            return 0.0;
        }
        const double k = 1.0 - d * d;
        return k * k;
    }

    // salts that keep the per-line and per-frame random draws apart
    enum class salt : std::uint32_t
    {
        wobble = 1,
        chroma_wobble,
        line_jitter,
        field,
        tracking_phase,
        tracking_line,
        tracking_edge,
        tracking_snow,
        head_switch_line,
        head_switch_noise,
        crease_slot,
        crease_line,
        vertical_jitter,
        phase,
        luma_noise,
        chroma_u,
        chroma_v,
        dropout,
        dropout_dash,
    };

    static std::uint32_t salted(std::uint32_t seed, salt s)
    {
        return core::noise::combine(seed, static_cast<std::uint32_t>(s));
    }

    static std::uint32_t line_hash(std::uint32_t seed, std::int64_t line)
    {
        return core::noise::combine(seed, static_cast<std::uint32_t>(line));
    }

    // what every pixel of one source row shares
    struct row_info
    {
        double dx = 0;        // horizontal shift of the picture, pixels
        double dy = 0;        // vertical shift, pixels
        double chroma_dx = 0; // extra shift of the color, pixels
        double tracking = 0;  // weight of the tracking band
        double crease = 0;    // weight of the crease band
        double head = 0;      // 0 above the head switch, rising to 1 at the bottom
        float phase_cos = 1;
        float phase_sin = 0;
        std::int64_t line = 0;
        double scan = 1;               // scan line brightness
        core::damage::dashes dropouts; // xy units
    };

    // ---- on-screen display: a 5 x 7 block font, each row's 5 bits left to right from bit 4

    using glyph = std::array<std::uint8_t, 7>;

    static constexpr glyph glyph_of(char c)
    {
        switch (c)
        {
        case '0':
            return {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
        case '1':
            return {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
        case '2':
            return {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F};
        case '3':
            return {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E};
        case '4':
            return {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
        case '5':
            return {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E};
        case '6':
            return {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E};
        case '7':
            return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
        case '8':
            return {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E};
        case '9':
            return {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C};
        case ':':
            return {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00};
        case '-':
            return {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
        case 'A':
            return {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
        case 'C':
            return {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
        case 'E':
            return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
        case 'F':
            return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
        case 'L':
            return {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
        case 'O':
            return {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
        case 'P':
            return {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
        case 'R':
            return {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
        case 'S':
            return {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
        case 'T':
            return {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
        case 'U':
            return {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
        case 'W':
            return {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A};
        case 'Y':
            return {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
        case '>': // play
            return {0x10, 0x18, 0x1C, 0x1E, 0x1C, 0x18, 0x10};
        case '<': // reverse play
            return {0x01, 0x03, 0x07, 0x0F, 0x07, 0x03, 0x01};
        case '|': // pause
            return {0x1B, 0x1B, 0x1B, 0x1B, 0x1B, 0x1B, 0x1B};
        case '#': // stop
            return {0x00, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x00};
        case '*': // record
            return {0x00, 0x0E, 0x1F, 0x1F, 0x1F, 0x0E, 0x00};
        default:
            return {};
        }
    }

    static constexpr int GLYPH_W = 5;
    static constexpr int GLYPH_H = 7;
    static constexpr int ADVANCE = GLYPH_W + 1;

    static bool lit(const std::string& text, int col, int row)
    {
        if (col < 0 || row < 0 || row >= GLYPH_H)
        {
            return false;
        }
        const auto index = static_cast<std::size_t>(col / ADVANCE);
        const int gc = col % ADVANCE;
        if (index >= text.size() || gc >= GLYPH_W)
        {
            return false;
        }
        return ((glyph_of(text[index])[static_cast<std::size_t>(row)] >> (GLYPH_W - 1 - gc)) & 1U) != 0;
    }

    struct label
    {
        std::string text;
        double x = 0; // top-left, pixels
        double y = 0;
    };

    static std::string status_text(status s)
    {
        switch (s)
        {
        case status::play:
            return "PLAY >";
        case status::pause:
            return "PAUSE |";
        case status::stop:
            return "STOP #";
        case status::record:
            return "REC *";
        case status::rewind:
            return "REW <<";
        case status::fast_forward:
            return "FF >>";
        case status::off:
            break;
        }
        return "";
    }

    static std::string counter_text(double seconds)
    {
        const bool negative = seconds < 0.0;
        const auto total = static_cast<std::int64_t>(std::floor(std::min(std::abs(seconds), 1e12)));
        const std::int64_t h = total / 3600;
        const std::int64_t m = total / 60 % 60;
        const std::int64_t s = total % 60;
        std::string out = negative && total > 0 ? "-" : "";
        out += std::to_string(h) + ":" + static_cast<char>('0' + m / 10) + static_cast<char>('0' + m % 10) + ":" +
               static_cast<char>('0' + s / 10) + static_cast<char>('0' + s % 10);
        return out;
    }

    // the frame in pixels: the host's frame where it gives a height, else the source bounds; the scan lines, bands
    // and the display are placed in it, so padding around the source doesn't move them
    struct area
    {
        double x0 = 0;
        double y0 = 0;
        double x1 = 0;
        double y1 = 0;

        [[nodiscard]] double width() const
        {
            return x1 - x0;
        }
        [[nodiscard]] double height() const
        {
            return y1 - y0;
        }
    };

    static area picture_of(const core::frame& f, const core::rect& src)
    {
        if (f.height > 0.0)
        {
            return {f.cx - f.width * 0.5, f.cy - f.height * 0.5, f.cx + f.width * 0.5, f.cy + f.height * 0.5};
        }
        return {static_cast<double>(src.x0), static_cast<double>(src.y0), static_cast<double>(src.x1),
                static_cast<double>(src.y1)};
    }

    // draws the enabled labels into the premultiplied `img`, laid out inside `picture`
    static void draw_osd(const core::image& img, const area& picture, const core::param_values& v, const core::frame& f,
                         double t)
    {
        const double cell = v.scalar(p::osd_size) * f.width / GLYPH_H;
        if (cell <= 0.0 || picture.width() <= 0.0 || picture.height() <= 0.0)
        {
            return;
        }
        const double margin_x = picture.x0 + 0.07 * picture.width();
        const double margin_y = picture.y0 + 0.07 * picture.height();
        std::vector<label> labels;
        const auto s = static_cast<status>(v.choice(p::osd_status));
        const bool blinks = v.toggle(p::osd_blink) && (s == status::pause || s == status::record);
        if (s != status::off && (!blinks || core::damage::floored_mod(t, 1.0) < 0.5))
        {
            labels.push_back({status_text(s), margin_x, margin_y});
        }
        constexpr std::array<const char*, 4> SPEEDS{"", "SP", "LP", "EP"};
        if (const int speed = v.choice(p::osd_speed); speed > 0)
        {
            const std::string text = SPEEDS[static_cast<std::size_t>(speed)];
            const double w = (static_cast<double>(text.size()) * ADVANCE - 1) * cell;
            labels.push_back({text, picture.x1 - 0.07 * picture.width() - w, margin_y});
        }
        if (v.toggle(p::osd_counter))
        {
            labels.push_back({counter_text(v.scalar(p::counter_start) + t), margin_x,
                              picture.y1 - 0.07 * picture.height() - GLYPH_H * cell});
        }
        const auto& col = v.vec(p::osd_color);
        const std::array<float, 3> color{static_cast<float>(col[0]), static_cast<float>(col[1]),
                                         static_cast<float>(col[2])};
        const bool shadow = v.toggle(p::osd_shadow);
        constexpr float SHADOW = 0.6f;
        for (const label& l : labels)
        {
            const double w = (static_cast<double>(l.text.size()) * ADVANCE + 1) * cell;
            const double h = (GLYPH_H + 1) * cell;
            const core::rect area{std::max(img.bounds.x0, static_cast<int>(std::floor(l.x))),
                                  std::max(img.bounds.y0, static_cast<int>(std::floor(l.y))),
                                  std::min(img.bounds.x1, static_cast<int>(std::ceil(l.x + w))),
                                  std::min(img.bounds.y1, static_cast<int>(std::ceil(l.y + h)))};
            if (area.empty())
            {
                continue;
            }
            core::parallel::for_pixels(area, [&](int x, int y) {
                const auto gx = static_cast<int>(std::floor((x + 0.5 - l.x) / cell));
                const auto gy = static_cast<int>(std::floor((y + 0.5 - l.y) / cell));
                float* d = img.at(x, y);
                if (lit(l.text, gx, gy))
                {
                    std::copy_n(color.begin(), 3, d);
                    d[3] = 1.0f;
                }
                else if (shadow && lit(l.text, gx - 1, gy - 1))
                {
                    std::transform(d, d + 3, d, [](float c) { return c * (1.0f - SHADOW); });
                    d[3] += SHADOW * (1.0f - d[3]);
                }
            });
        }
    }

    // ---- the tape

    static std::vector<row_info> rows_of(const core::render_args& args, const core::rect& b, const area& pic)
    {
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const double t = args.time;
        const double height = pic.height();
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const std::uint32_t frame_seed = core::noise::combine(seed, core::noise::cell(args.frame_number()));
        const double line_px = height / v.scalar(p::lines);

        const double wobble_px = f.to_px(v.scalar(p::wobble));
        const double wobble_t = t * v.scalar(p::wobble_speed);
        const double chroma_wobble_px = f.to_px(v.scalar(p::chroma_wobble));
        const double jitter_px = f.to_px(v.scalar(p::line_jitter));
        const double field_px =
            f.to_px(v.scalar(p::field_offset)) * core::noise::signed_unit(salted(frame_seed, salt::field));
        const double vertical_px = std::round(v.scalar(p::vertical_jitter) *
                                              core::noise::signed_unit(salted(frame_seed, salt::vertical_jitter))) *
                                   line_px;

        // the tracking band rolls through the picture and around again; below 0 Tracking Error is the same as 0
        const double tracking = std::max(0.0, v.scalar(p::tracking));
        const double track_half = f.to_px(v.scalar(p::tracking_height)) * 0.5;
        const double track_centre =
            pic.y0 - track_half +
            core::damage::floored_mod(
                t * v.scalar(p::tracking_speed) + core::noise::unit(salted(seed, salt::tracking_phase)), 1.0) *
                (height + 2.0 * track_half);
        constexpr double TRACKING_SHIFT = 0.04; // frame widths at Tracking Error 1

        const double head_shift_px = f.to_px(v.scalar(p::head_switch));
        const double head_px = f.to_px(v.scalar(p::head_switch_height));
        const double head_top = pic.y1 - head_px;

        // a crease may run down the picture once per pass, a pass taking 1 / |Crease Speed| seconds; negative speeds
        // run it up the picture, as negative Tracking Speed does the tracking band
        const double crease_phase = t * v.scalar(p::crease_speed);
        const double crease_slot = std::floor(crease_phase);
        const bool creased =
            core::noise::unit(core::noise::combine(salted(seed, salt::crease_slot), core::noise::cell(crease_slot))) <
            v.scalar(p::crease);
        const double crease_half = f.to_px(v.scalar(p::crease_height)) * 0.5;
        const double crease_centre = pic.y0 - crease_half + (crease_phase - crease_slot) * (height + 2.0 * crease_half);
        constexpr double CREASE_SHIFT = 0.03;

        const double phase_noise = v.scalar(p::color_phase_noise);
        const double hue = v.scalar(p::hue_shift) + grade_of(v.choice(p::tape_grade)).hue;
        const double scanlines = v.scalar(p::scanlines);
        const double dropouts = v.scalar(p::dropouts);
        // one dropout line per scan line; the gaps are long enough that most lines get one to three streaks
        constexpr double HUGE_Y = 1e18;
        const core::damage::dropout_spec dropout{.amount = 1.0,
                                                 .scale = 1.0,
                                                 .gap_min = 0.1,
                                                 .gap_max = 1.5,
                                                 .len_min = 0.0,
                                                 .len_max = core::XY_PER_FRAME_UNIT * v.scalar(p::dropout_length),
                                                 .y_lo = -HUGE_Y,
                                                 .y_hi = HUGE_Y,
                                                 .dash_seed = salted(frame_seed, salt::dropout_dash)};

        std::vector<row_info> rows(static_cast<std::size_t>(b.height()));
        core::parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                row_info& r = rows[static_cast<std::size_t>(y - b.y0)];
                const double py = y + 0.5;
                const double in_lines = (py - pic.y0) / line_px;
                r.line = static_cast<std::int64_t>(std::floor(std::clamp(in_lines, -1e15, 1e15)));
                const double ny = f.to_ny(py);

                r.dx = wobble_px * (2.0 * core::noise::fbm_2d(salted(seed, salt::wobble), wobble_t, ny * 6.0, 2) - 1.0);
                r.dx += jitter_px * core::noise::signed_unit(line_hash(salted(frame_seed, salt::line_jitter), r.line));
                r.dx += (r.line & 1) != 0 ? field_px : 0.0;
                r.dy = vertical_px;
                r.chroma_dx =
                    chroma_wobble_px *
                    (2.0 * core::noise::value_2d(salted(seed, salt::chroma_wobble), wobble_t * 1.7, ny * 3.0) - 1.0);

                if (tracking > 0.0)
                {
                    const double ragged = 0.6 + 0.4 * core::noise::value_2d(salted(frame_seed, salt::tracking_edge),
                                                                            0.0, static_cast<double>(r.line) * 0.3);
                    r.tracking = tracking * bump(py - track_centre, track_half * ragged);
                    r.dx += r.tracking * f.to_px(TRACKING_SHIFT) *
                            core::noise::signed_unit(line_hash(salted(frame_seed, salt::tracking_line), r.line));
                }
                if (head_px > 0.0 && py > head_top && py < pic.y1)
                {
                    r.head = std::min(1.0, (py - head_top) / head_px);
                    r.dx += head_shift_px * (0.4 + 0.6 * r.head) *
                            (1.0 + 0.4 * core::noise::signed_unit(
                                             line_hash(salted(frame_seed, salt::head_switch_line), r.line)));
                }
                if (creased)
                {
                    r.crease = bump(py - crease_centre, crease_half);
                    // the crease drags the picture above it down and tears it sideways
                    r.dy += r.crease * crease_half;
                    r.dx += r.crease * f.to_px(CREASE_SHIFT) *
                            core::noise::signed_unit(line_hash(salted(frame_seed, salt::crease_line), r.line));
                }

                const double turns =
                    hue + phase_noise * core::noise::signed_unit(line_hash(salted(frame_seed, salt::phase), r.line));
                r.phase_cos = static_cast<float>(std::cos(TAU * turns));
                r.phase_sin = static_cast<float>(std::sin(TAU * turns));
                r.scan = 1.0 - scanlines * (1.0 - core::color::nsin(in_lines - static_cast<double>(r.line) - 0.25));

                // a line that drops out carries a few streaks with random gaps
                const std::uint32_t h = line_hash(salted(frame_seed, salt::dropout), r.line);
                if (dropout.len_max > 0.0 && core::noise::unit(h) < dropouts)
                {
                    r.dropouts = core::damage::dropout_row(dropout, static_cast<double>(r.line) + 0.5);
                }
            }
        });
        return rows;
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const core::rect& b = args.src.bounds;
        const area pic = picture_of(f, b);
        const core::image& dst = args.dst;
        if (b.empty())
        {
            core::parallel::for_pixels(dst.bounds, [&](int x, int y) { std::fill_n(dst.at(x, y), 4, 0.0f); });
            return;
        }

        // text recorded onto the tape goes through everything after it
        const bool on_tape = v.toggle(p::osd_on_tape);
        const core::buffer stamped = on_tape ? core::buffer::copy_of(args.src) : core::buffer{};
        if (on_tape)
        {
            draw_osd(stamped.view(), pic, v, f, args.time);
        }
        const core::image& src = on_tape ? stamped.view() : args.src;

        const std::vector<row_info> rows = rows_of(args, b, pic);
        const auto row = [&](int y) -> const row_info& { return rows[static_cast<std::size_t>(y - b.y0)]; };

        // the displaced picture split into premultiplied luma (Y, A) and color (U, V, A)
        const core::buffer luma = core::buffer::uninitialized(b, 2);
        const core::buffer chroma = core::buffer::uninitialized(b, 3);
        core::parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const core::memory::scratch<float> moved(static_cast<std::size_t>(b.width()) * 4);
            for (int y = y_begin; y < y_end; ++y)
            {
                const row_info& r = row(y);
                core::sample::shifted_row<4>(src, b.x0 + 0.5 - r.dx, y + 0.5 - r.dy, moved.data(), b.width());
                const float* s = moved.data();
                float* l = luma.view().at(b.x0, y);
                float* ch = chroma.view().at(b.x0, y);
                for (int x = 0; x < b.width(); ++x)
                {
                    const yuv c = to_yuv(s + (static_cast<std::ptrdiff_t>(x) * 4));
                    l[x * 2] = c.y;
                    l[(x * 2) + 1] = s[(x * 4) + 3];
                    ch[x * 3] = c.u;
                    ch[(x * 3) + 1] = c.v;
                    ch[(x * 3) + 2] = s[(x * 4) + 3];
                }
            }
        });
        // the tape carries little luma detail and far less color; the deck's sharpening rings around edges
        const double luma_soft = core::blur::amount_px(v.scalar(p::luma_softness), f);
        core::blur::gaussian(luma.view(), luma_soft, 0.0);
        const double sharpen = v.scalar(p::sharpen);
        const double sharpen_width = core::blur::amount_px(v.scalar(p::sharpen_width), f);
        if (sharpen != 0.0 && sharpen_width > 0.0)
        {
            const core::buffer wide = core::buffer::uninitialized(b, 1);
            core::blur::gaussian(luma.view(), wide.view(), sharpen_width, 0.0, core::blur::edge::transparent, 1);
            const auto k = static_cast<float>(sharpen);
            core::rows::each(b, [&](int y) {
                float* l = luma.view().at(b.x0, y);
                const float* w = wide.view().at(b.x0, y);
                for (int x = 0; x < b.width(); ++x)
                {
                    l[x * 2] += k * (l[x * 2] - w[x]);
                }
            });
        }
        const double chroma_soft = core::blur::amount_px(v.scalar(p::chroma_softness), f);
        constexpr double CHROMA_VERTICAL = 0.5;
        core::blur::gaussian(chroma.view(), chroma_soft, chroma_soft * CHROMA_VERTICAL);

        const grade_spec g = grade_of(v.choice(p::tape_grade));
        const double lift = g.lift + v.scalar(p::black_level);
        const auto saturation = static_cast<float>(g.saturation * v.scalar(p::saturation));
        const auto u_cast = static_cast<float>(g.u_cast);
        const auto v_cast = static_cast<float>(g.v_cast);
        const double shift_x = f.to_px(v.scalar(p::chroma_shift_x));
        const double shift_y = f.to_px(v.scalar(p::chroma_shift_y));

        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const std::uint32_t frame_seed = core::noise::combine(seed, core::noise::cell(args.frame_number()));
        const std::uint32_t luma_seed = salted(frame_seed, salt::luma_noise);
        const std::uint32_t u_seed = salted(frame_seed, salt::chroma_u);
        const std::uint32_t v_seed = salted(frame_seed, salt::chroma_v);
        const std::uint32_t snow_seed = salted(frame_seed, salt::tracking_snow);
        const std::uint32_t head_seed = salted(frame_seed, salt::head_switch_noise);
        const auto luma_noise = static_cast<float>(v.scalar(p::luma_noise));
        const auto chroma_noise = static_cast<float>(v.scalar(p::chroma_noise));
        const double head_noise = v.scalar(p::head_switch_noise);
        const double size = v.scalar(p::noise_size);
        constexpr double CHROMA_NOISE_STRETCH = 4.0;
        constexpr float EPSILON = 1e-6f;

        const core::image& lv = luma.view();
        const core::image& cv = chroma.view();
        const core::rect in = core::rows::clear_outside(dst, b);
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            const int n = in.width();
            core::noise::row_noise cache;
            const core::memory::scratch<float> work(static_cast<std::size_t>(std::max(n, 0)) * 8);
            float* noise = work.data();
            float* keep = noise + n;
            float* py = keep + n;
            float* pu = py + n;
            float* pv = pu + n;
            float* color = pv + n;
            const double nx = f.to_nx(in.x0 + 0.5);
            const double step = 1.0 / f.width;
            for (int y = y_begin; y < y_end; ++y)
            {
                const row_info& r = row(y);
                const auto line = static_cast<double>(r.line);
                // the noise at frame position nx * scale along the row
                const auto noise_at = [&](std::uint32_t s, double scale, double at) FFX_INLINE_LAMBDA {
                    cache.fbm_2d(s, nx / scale, step / scale, at, 1, noise, n);
                };
                core::sample::shifted_row<3>(cv, in.x0 + 0.5 - shift_x - r.chroma_dx, y + 0.5 + shift_y, color, n);
                const float* l = lv.at(in.x0, y);
                const auto knee = static_cast<float>(g.knee);
                const auto base = static_cast<float>(lift);
                const auto gain = static_cast<float>((1.0 - lift) * g.gain);
                for (int x = 0; x < n; ++x)
                {
                    const float a = l[(x * 2) + 1];
                    const float ca = color[(x * 3) + 2];
                    const float inv = a > EPSILON ? 1.0f / a : 0.0f;
                    const float c_inv = ca > EPSILON ? 1.0f / ca : 0.0f;
                    const float u = color[x * 3] * c_inv;
                    const float w = color[(x * 3) + 1] * c_inv;
                    const float level = l[x * 2] * inv;
                    py[x] = base + (gain * (knee < 1.0f ? roll_off(level, knee) : level));
                    pu[x] = (saturation * ((u * r.phase_cos) - (w * r.phase_sin))) + u_cast;
                    pv[x] = (saturation * ((u * r.phase_sin) + (w * r.phase_cos))) + v_cast;
                    keep[x] = 1.0f;
                }
                const auto add = [&](float* to, float k) {
                    for (int x = 0; x < n; ++x)
                    {
                        to[x] += k * ((2.0f * noise[x]) - 1.0f);
                    }
                };
                float kept = 1.0f;
                if (luma_noise != 0.0f)
                {
                    noise_at(luma_seed, size, line);
                    add(py, luma_noise);
                }
                if (chroma_noise != 0.0f)
                {
                    noise_at(u_seed, size * CHROMA_NOISE_STRETCH, line * 0.5);
                    add(pu, chroma_noise);
                    noise_at(v_seed, size * CHROMA_NOISE_STRETCH, line * 0.5);
                    add(pv, chroma_noise);
                }
                if (r.tracking > 0.0)
                {
                    // snow: bright specks streaked along the line
                    noise_at(snow_seed, size * 0.7, line);
                    const auto k = static_cast<float>(r.tracking * 1.5);
                    for (int x = 0; x < n; ++x)
                    {
                        py[x] += k * std::max(0.0f, noise[x] - 0.6f);
                    }
                    kept *= static_cast<float>(1.0 - 0.7 * std::min(1.0, r.tracking));
                }
                if (r.head > 0.0)
                {
                    noise_at(head_seed, size * 0.5, line);
                    add(py, static_cast<float>(head_noise * r.head));
                    kept *= static_cast<float>(1.0 - 0.5 * r.head * std::min(1.0, head_noise));
                }
                if (r.crease > 0.0)
                {
                    noise_at(snow_seed, size, line + 0.5);
                    const auto k = static_cast<float>(r.crease * 0.3);
                    for (int x = 0; x < n; ++x)
                    {
                        py[x] += k * noise[x];
                    }
                    kept *= static_cast<float>(1.0 - 0.6 * r.crease);
                }
                for (int x = 0; x < n && !r.dropouts.empty(); ++x)
                {
                    // a white streak that fades along its tail
                    if (const double along =
                            core::damage::dash_fraction(r.dropouts, (nx + (step * x)) * core::XY_PER_FRAME_UNIT);
                        along >= 0.0)
                    {
                        const auto k = static_cast<float>(1.0 - along);
                        py[x] = core::color::lerp(py[x], 1.0f, 0.9f * k);
                        keep[x] = 1.0f - k;
                    }
                }
                const auto scan = static_cast<float>(r.scan);
                float* d = dst.at(in.x0, y);
                for (int x = 0; x < n; ++x)
                {
                    const float k = keep[x] * kept * scan;
                    const core::color::rgb c = to_rgb({py[x] * scan, pu[x] * k, pv[x] * k});
                    const float a = l[(x * 2) + 1];
                    d[x * 4] = c[0] * a;
                    d[(x * 4) + 1] = c[1] * a;
                    d[(x * 4) + 2] = c[2] * a;
                    d[(x * 4) + 3] = a;
                }
            }
        });

        if (!on_tape)
        {
            draw_osd(dst, pic, v, f, args.time);
        }

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_vhs",
            .name = "f_vhs",
            .category = "Functional Stylize",
            .description = "Plays the clip back from a worn video tape: soft smeared color, tape noise, tracking "
                           "errors, head switching and an optional deck display.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::vhs
