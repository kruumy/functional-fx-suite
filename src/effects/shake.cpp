#include "effects/shake.hpp"
#include "core/mask.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include "core/zdepth.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::shake
{
    enum class p : std::uint8_t
    {
        style,
        amplitude,
        frequency,
        phase,
        drift,
        center_bias,
        stillness,
        twitch_frequency,
        z_dist,
        motion_blur,
        mo_blur_length,
        seed,
        wrap,
        x_group,
        x_rand_amp,
        x_rand_freq,
        x_wave_amp,
        x_wave_freq,
        x_phase,
        x_group_end,
        y_group,
        y_rand_amp,
        y_rand_freq,
        y_wave_amp,
        y_wave_freq,
        y_phase,
        y_group_end,
        z_group,
        z_rand_amp,
        z_rand_freq,
        z_wave_amp,
        z_wave_freq,
        z_phase,
        z_group_end,
        tilt_group,
        tilt_rand_amp,
        tilt_rand_freq,
        tilt_wave_amp,
        tilt_wave_freq,
        tilt_phase,
        tilt_group_end,
        channels_group,
        red_amplitude,
        green_amplitude,
        blue_amplitude,
        red_phase,
        green_phase,
        blue_phase,
        rgb_randomness,
        rgb_frequency,
        channels_group_end,
        mask_use,
        blur_mask,
        invert_mask,
        depth_group,
        parallax,
        near_depth,
        far_depth,
        z_buffer_type,
        zbuffer_use,
        show,
        depth_group_end,
        count
    };

    // popup order of the "Style" menu
    enum class style : std::uint8_t
    {
        normal,
        twitchy,
        jumpy
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    static constexpr int STYLE = static_cast<int>(p::style);
    static constexpr std::uint32_t TWITCHY_ONLY = 1U << static_cast<int>(style::twitchy);
    static constexpr std::uint32_t JUMPY_ONLY = 1U << static_cast<int>(style::jumpy);

    // amplitudes are frame-width units, tilt degrees; Near Depth and Far Depth are depths (0 near, 1 far) read from the
    // Depth Map layer, and Parallax is how much less the far depth moves than the near one (1: far stays put, above 1:
    // far moves against near, as if the camera swung around a point in the scene)
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "style", "Style", "Normal|Twitchy|Jumpy"),
        param::scalar(2, "amplitude", "Amplitude").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(3, "frequency", "Frequency").value(8).range(0, UNBOUNDED).slider(0.1, 30),
        param::scalar(4, "phase", "Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(5, "drift", "Drift").value(0.3).range(0, 1).enabled_when(STYLE, JUMPY_ONLY),
        param::scalar(6, "center_bias", "Center Bias")
            .value(0)
            .range(0, UNBOUNDED)
            .slider(0, 1)
            .enabled_when(STYLE, JUMPY_ONLY),
        param::scalar(7, "stillness", "Stillness").value(0.7).range(0, 1).enabled_when(STYLE, TWITCHY_ONLY),
        param::scalar(8, "twitch_frequency", "Twitch Frequency")
            .value(2)
            .range(0, UNBOUNDED)
            .slider(0.1, 30)
            .enabled_when(STYLE, TWITCHY_ONLY),
        param::scalar(9, "z_dist", "Z Dist").value(1).range(0.001, UNBOUNDED).slider(0.1, 2),
        param::toggle(10, "motion_blur", "Motion Blur"),
        param::scalar(11, "mo_blur_length", "Mo Blur Length").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(12, "seed", "Seed").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::choice(13, "wrap", "Wrap", "No|Tile|Reflect").value(2),
        param::group(14, "x_shake", "X Shake"),
        param::scalar(15, "x_rand_amp", "X Rand Amp").value(0.2).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(16, "x_rand_freq", "X Rand Freq").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(17, "x_wave_amp", "X Wave Amp").value(0).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(18, "x_wave_freq", "X Wave Freq").value(0.5).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(19, "x_phase", "X Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::group_end(20, "x_shake_end"),
        param::group(21, "y_shake", "Y Shake"),
        param::scalar(22, "y_rand_amp", "Y Rand Amp").value(0.1).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(23, "y_rand_freq", "Y Rand Freq").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(24, "y_wave_amp", "Y Wave Amp").value(0).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(25, "y_wave_freq", "Y Wave Freq").value(0.5).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(26, "y_phase", "Y Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::group_end(27, "y_shake_end"),
        param::group(28, "z_shake", "Z Shake"),
        param::scalar(29, "z_rand_amp", "Z Rand Amp").value(0).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(30, "z_rand_freq", "Z Rand Freq").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(31, "z_wave_amp", "Z Wave Amp").value(0).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(32, "z_wave_freq", "Z Wave Freq").value(0.5).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(33, "z_phase", "Z Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::group_end(34, "z_shake_end"),
        param::group(35, "tilt_shake", "Tilt Shake"),
        param::scalar(36, "tilt_rand_amp", "Tilt Rand Amp").value(0).range(0, UNBOUNDED).slider(0, 90),
        param::scalar(37, "tilt_rand_freq", "Tilt Rand Freq").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(38, "tilt_wave_amp", "Tilt Wave Amp").value(0).range(0, UNBOUNDED).slider(0, 90),
        param::scalar(39, "tilt_wave_freq", "Tilt Wave Freq").value(0.5).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(40, "tilt_phase", "Tilt Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::group_end(41, "tilt_shake_end"),
        param::group(42, "channels", "Channels"),
        param::scalar(43, "red_amplitude", "Red Amplitude").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(44, "green_amplitude", "Green Amplitude").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(45, "blue_amplitude", "Blue Amplitude").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(46, "red_phase", "Red Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-0.1, 0.1),
        param::scalar(47, "green_phase", "Green Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-0.1, 0.1),
        param::scalar(48, "blue_phase", "Blue Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-0.1, 0.1),
        param::scalar(49, "rgb_randomness", "RGB Randomness").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(50, "rgb_frequency", "RGB Frequency").value(2).range(0, UNBOUNDED).slider(0.1, 30),
        param::group_end(51, "channels_end"),
        param::choice(52, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(53, "blur_mask", "Blur Mask").value(0.05).range(0, UNBOUNDED).slider(0, 2),
        param::toggle(54, "invert_mask", "Invert Mask"),
        param::group(55, "depth_parallax", "Depth Parallax"),
        param::scalar(56, "parallax", "Parallax").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(57, "near_depth", "Near Depth").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(58, "far_depth", "Far Depth").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::choice(59, "z_buffer_type", "Z Buffer Type", "Black is Near|White is Near").value(1),
        param::choice(60, "zbuffer_use", "ZBuffer Use", "Luma|Alpha"),
        param::choice(61, "show", "Show", "Result|Depth"),
        param::group_end(62, "depth_parallax_end"),
    };

    struct axis
    {
        double rand_amp = 0;
        double rand_freq = 0;
        double wave_amp = 0;
        double wave_freq = 0;
        double phase = 0;
    };

    // everything that drives one shake path; per-channel shakes get their own copy
    struct motion
    {
        std::array<axis, 4> axes{}; // x, y, z, tilt
        double amplitude = 1;
        double frequency = 8;
        double phase = 0;
        double seed = 0;
        double z_dist = 1;
        bool jumpy = false;
        double drift = 0;
        bool twitchy = false;
        double stillness = 0;
        double twitch_frequency = 0;
        double extra_amp = 0; // per-channel randomness on top of the shared shake
        std::uint32_t extra_seed = 0;
        double extra_freq = 0;
    };

    // q = zoom * rotate(n + shift), in normalized frame units
    struct transform
    {
        double zoom = 1;
        double cos_t = 1;
        double sin_t = 0;
        double shift_x = 0;
        double shift_y = 0;
        double base_zoom = 1; // Z Dist, the zoom without Z shake

        // the shift and Z shake times k, as seen by a surface at another depth; tilt turns every depth alike
        [[nodiscard]] transform scaled(double k) const
        {
            if (k == 1.0)
            {
                return *this;
            }
            return {base_zoom + ((zoom - base_zoom) * k), cos_t, sin_t, shift_x * k, shift_y * k, base_zoom};
        }

        [[nodiscard]] std::array<double, 2> apply(double nx, double ny) const
        {
            const double x = nx + shift_x;
            const double y = ny + shift_y;
            return {zoom * (cos_t * x - sin_t * y), zoom * (sin_t * x + cos_t * y)};
        }
    };

    // smooth bump of radius 1.5 knots that the shake noise blends its knots with
    static double knot_weight(double x)
    {
        const double d = std::abs(x) / 1.5;
        return d < 0.5 ? 1.0 - 2.0 * d * d : d < 1.0 ? 2.0 * (1.0 - d) * (1.0 - d) : 0.0;
    }

    // random values in [-1, 1) at integer times, blended by knot_weight and normalized
    static double knot_noise(std::uint32_t seed, double t)
    {
        const double i = std::floor(t);
        double sum = 0.0;
        double weights = 0.0;
        for (int k = -1; k <= 2; ++k)
        {
            const double w = knot_weight(t - (i + k));
            sum += w * core::noise::signed_unit(core::noise::combine(seed, core::noise::cell(i) + k));
            weights += w;
        }
        return weights > 0.0 ? sum / weights : 0.0;
    }

    // random levels held over segments of random length (mean one cycle, repeating every 1024),
    // sliding to the next level for the last `drift` fraction of each segment
    static double jumpy_noise(std::uint32_t seed, double u, double drift)
    {
        constexpr int SEGMENTS = 1024;
        // segment lengths are squared uniforms rescaled to a mean of 1
        std::array<double, SEGMENTS + 1> starts{};
        const std::uint32_t length_seed = core::noise::combine(seed, 0x5e6aU);
        for (int j = 0; j < SEGMENTS; ++j)
        {
            const double v = core::noise::unit(core::noise::combine(length_seed, static_cast<std::uint32_t>(j)));
            starts[j + 1] = starts[j] + v * v;
        }
        const double scale = SEGMENTS / starts[SEGMENTS];
        const double cycle = std::floor(u / SEGMENTS);
        const double pos = (u - cycle * SEGMENTS) / scale;
        const auto it = std::upper_bound(starts.begin() + 1, starts.end(), pos);
        const auto j = static_cast<int>(std::min<std::ptrdiff_t>(it - starts.begin(), SEGMENTS) - 1);
        const double length = starts[j + 1] - starts[j];
        const double f = length > 0.0 ? (pos - starts[j]) / length : 1.0;
        const std::uint32_t index = core::noise::cell(cycle * SEGMENTS) + static_cast<std::uint32_t>(j);
        const double a = core::noise::signed_unit(core::noise::combine(seed, index));
        const double b = core::noise::signed_unit(core::noise::combine(seed, index + 1));
        const double t = drift > 0.0 ? std::clamp((f - (1.0 - drift)) / drift, 0.0, 1.0) : 0.0;
        return a + (b - a) * t;
    }

    // 1 while shaking, 0 while still; still for about `stillness` of the time
    static double twitch(std::uint32_t seed, double time, double freq, double stillness)
    {
        return core::noise::unit(core::noise::combine(seed, core::noise::cell(std::floor(time * freq)))) > stillness
                   ? 1.0
                   : 0.0;
    }

    static double smooth_twitch(std::uint32_t seed, double time, double freq, double stillness, double dt)
    {
        return (twitch(seed, time - dt, freq, stillness) + twitch(seed, time, freq, stillness) +
                twitch(seed, time + dt, freq, stillness)) /
               3.0;
    }

    static double shift(const motion& m, const axis& a, std::uint32_t seed, double t, double twitch_scale)
    {
        const double u = t * a.rand_freq;
        const double rand = m.jumpy ? jumpy_noise(seed, u, m.drift) : knot_noise(seed, u);
        const double wave = std::sin(2.0 * std::numbers::pi * t * a.wave_freq);
        const double extra =
            m.extra_amp != 0.0 ? knot_noise(core::noise::combine(seed, m.extra_seed), u * m.extra_freq) : 0.0;
        return twitch_scale *
               (m.amplitude * (a.rand_amp * rand + a.wave_amp * wave) + m.extra_amp * a.rand_amp * extra);
    }

    static transform evaluate(const motion& m, double time, double dt)
    {
        const double twitch_scale =
            m.twitchy ? smooth_twitch(core::noise::seed_bits(m.seed), time, m.twitch_frequency, m.stillness, dt) : 1.0;
        std::array<double, 4> s{};
        for (std::size_t k = 0; k < s.size(); ++k)
        {
            const axis& a = m.axes[k];
            const double t = (time - (a.phase + m.phase)) * m.frequency;
            s[k] = shift(m, a, core::noise::seed_bits(m.seed + 0.1 * static_cast<double>(k + 1)), t, twitch_scale);
        }
        const double angle = s[3] * std::numbers::pi / 180.0;
        return transform{m.z_dist + s[2], std::cos(angle), std::sin(angle), s[0], s[1], m.z_dist};
    }

    static motion read_motion(const core::param_values& v)
    {
        motion m;
        const auto read_axis = [&](p rand_amp) {
            const auto first = static_cast<std::uint8_t>(rand_amp);
            const auto at = [&](int offset) { return v.scalar(static_cast<p>(first + offset)); };
            return axis{at(0), at(1), at(2), at(3), at(4)};
        };
        m.axes = {read_axis(p::x_rand_amp), read_axis(p::y_rand_amp), read_axis(p::z_rand_amp),
                  read_axis(p::tilt_rand_amp)};
        m.amplitude = v.scalar(p::amplitude);
        m.frequency = v.scalar(p::frequency);
        m.phase = v.scalar(p::phase);
        m.seed = v.scalar(p::seed);
        m.z_dist = v.scalar(p::z_dist);
        switch (static_cast<style>(v.choice(p::style)))
        {
        case style::normal:
            break;
        case style::twitchy:
            m.frequency *= 10.0;
            m.twitchy = true;
            m.stillness = v.scalar(p::stillness);
            m.twitch_frequency = v.scalar(p::twitch_frequency);
            break;
        case style::jumpy:
            // jumps snap back to centre with probability center_bias, at four times the shake rate
            m.jumpy = true;
            m.drift = v.scalar(p::drift);
            m.twitchy = true;
            m.stillness = v.scalar(p::center_bias);
            m.twitch_frequency = 4.0 * m.frequency;
            break;
        }
        return m;
    }

    // one warp pass: current and next-frame transforms plus the motion-blur sample count
    struct pass
    {
        transform now;
        transform next;
        int samples = 1;
        double length = 0;
    };

    // the Depth Map layer remapped so Near Depth reads 0 and Far Depth 1; off without a layer or with Parallax 0
    struct depth_field
    {
        core::buffer z;
        double near = 0;
        double span = 1;
        double parallax = 0;
        core::sample::wrap mode = core::sample::wrap::none;

        [[nodiscard]] bool on() const
        {
            return z.view_if_set() != nullptr && parallax != 0.0;
        }

        // how much a surface at depth t moves, relative to the near one
        [[nodiscard]] double scale(double t) const
        {
            return 1.0 - (parallax * t);
        }

        // the remapped depth at continuous pixel position (x, y). Without Wrap the depth map's edge pixels extend
        // outward, so a spot past the frame takes the depth of the edge it left rather than reading as nearest. Far
        // Depth below Near Depth reverses the range; an empty range is a hard cut at Near Depth
        [[nodiscard]] FFX_INLINE double at(double x, double y) const
        {
            const core::image& img = z.view();
            // an empty depth image has no edge to clamp to; bilinear reads it as 0
            if (mode == core::sample::wrap::none && !img.bounds.empty())
            {
                x = std::clamp(x, img.bounds.x0 + 0.5, img.bounds.x1 - 0.5);
                y = std::clamp(y, img.bounds.y0 + 0.5, img.bounds.y1 - 0.5);
            }
            return remap(core::sample::bilinear(img, x, y, mode)[0]);
        }

        [[nodiscard]] double remap(double d) const
        {
            return span != 0.0 ? std::clamp((d - near) / span, 0.0, 1.0) : (d >= near ? 1.0 : 0.0);
        }
    };

    static pass make_pass(const motion& m, const core::render_args& args, bool blur, double blur_length,
                          double max_scale)
    {
        pass ps{evaluate(m, args.time, args.frame_duration), {}, 1, 0};
        if (!blur || blur_length <= 0.0)
        {
            return ps;
        }
        ps.next = evaluate(m, args.time + args.frame_duration, args.frame_duration);
        ps.length = blur_length;
        // enough samples that neighbouring taps are about a pixel apart at the frame corners, for the surface that
        // moves most
        const core::rect& b = args.src.bounds;
        double travel = 0.0;
        for (const double k : {1.0, max_scale})
        {
            const transform now = ps.now.scaled(k);
            const transform next = ps.next.scaled(k);
            for (const auto& [px, py] :
                 {std::array{b.x0, b.y0}, std::array{b.x1, b.y0}, std::array{b.x0, b.y1}, std::array{b.x1, b.y1}})
            {
                const double nx = args.geometry.to_nx(px);
                const double ny = args.geometry.to_ny(py);
                const auto q0 = now.apply(nx, ny);
                const auto q1 = next.apply(nx, ny);
                travel = std::max(travel, std::hypot(q1[0] - q0[0], q1[1] - q0[1]) * args.geometry.width * blur_length);
            }
        }
        constexpr int MAX_SAMPLES = 64;
        ps.samples = std::clamp(static_cast<int>(std::ceil(travel)) + 1, 1, MAX_SAMPLES);
        return ps;
    }

    // where output point n reads the source, in pixels, for a surface whose motion is scaled by k, f of the way
    // along the motion-blur streak
    static std::array<double, 2> source_px(const core::frame& g, const pass& ps, double f, double k, double nx,
                                           double ny)
    {
        auto q = ps.now.scaled(k).apply(nx, ny);
        if (f != 0.0)
        {
            const auto q1 = ps.next.scaled(k).apply(nx, ny);
            q = {q[0] + ((q1[0] - q[0]) * f), q[1] + ((q1[1] - q[1]) * f)};
        }
        return {g.to_px_x(q[0]), g.to_px_y(q[1])};
    }

    // inside a hard depth edge, steps toward its far side, so a gap the near surface opens is filled by stretching the
    // surface behind it rather than the blend along the edge
    FFX_INLINE static std::array<double, 2> far_side(const depth_field& z, std::array<double, 2> p)
    {
        constexpr double EDGE = 0.25; // remapped depth change per pixel that counts as an edge
        constexpr int MAX_STEPS = 3;
        for (int i = 0; i < MAX_STEPS; ++i)
        {
            const double gx = (z.at(p[0] + 1.0, p[1]) - z.at(p[0] - 1.0, p[1])) / 2.0;
            const double gy = (z.at(p[0], p[1] + 1.0) - z.at(p[0], p[1] - 1.0)) / 2.0;
            const double slope = std::hypot(gx, gy);
            if (slope < EDGE)
            {
                break;
            }
            p = {p[0] + (gx / slope), p[1] + (gy / slope)};
        }
        return p;
    }

    // the source position for output point n. With depth, every depth t would read the source at its own spot; the
    // pixel shown is the nearest surface whose depth matches the spot it would be read from, found by marching t from
    // near to far in about one-pixel steps
    FFX_INLINE static std::array<double, 2> locate(const core::frame& g, const pass& ps, const depth_field& z, double f,
                                                   double nx, double ny)
    {
        const auto at = [&](double t) { return source_px(g, ps, f, z.scale(t), nx, ny); };
        const auto p0 = at(0.0);
        if (!z.on())
        {
            return p0;
        }
        const auto p1 = at(1.0);
        // one-pixel steps up to 64; motion blur averages many samples, so each gets fewer, down to 8
        constexpr int MAX_STEPS = 64;
        constexpr int MIN_BLUR_STEPS = 8;
        const int max_steps = std::max(MIN_BLUR_STEPS, MAX_STEPS / ps.samples);
        const int steps =
            std::clamp(static_cast<int>(std::ceil(std::hypot(p1[0] - p0[0], p1[1] - p0[1]))), 1, max_steps);
        // miss > 0 while the spot read for depth t holds something farther than t
        double t_prev = 0.0;
        double miss_prev = z.at(p0[0], p0[1]);
        if (miss_prev <= 0.0)
        {
            return far_side(z, p0);
        }
        for (int i = 1; i <= steps; ++i)
        {
            const double t = static_cast<double>(i) / steps;
            const auto p = i == steps ? p1 : at(t);
            const double miss = z.at(p[0], p[1]) - t;
            if (miss <= 0.0)
            {
                const double root = t_prev + ((t - t_prev) * miss_prev / (miss_prev - miss));
                return far_side(z, at(root));
            }
            t_prev = t;
            miss_prev = miss;
        }
        return p1;
    }

    FFX_INLINE static core::sample::pixel warp(const core::render_args& args, const pass& ps, const depth_field& z,
                                               double nx, double ny, core::sample::wrap mode)
    {
        const core::frame& g = args.geometry;
        if (ps.samples <= 1)
        {
            const auto p = locate(g, ps, z, 0.0, nx, ny);
            return core::sample::bilinear(args.src, p[0], p[1], mode);
        }
        core::sample::pixel sum{};
        for (int i = 0; i < ps.samples; ++i)
        {
            const double f = ps.length * i / (ps.samples - 1);
            const auto p = locate(g, ps, z, f, nx, ny);
            const auto px = core::sample::bilinear(args.src, p[0], p[1], mode);
            for (int c = 0; c < 4; ++c)
            {
                sum[c] += px[c];
            }
        }
        const float inv = 1.0f / static_cast<float>(ps.samples);
        for (float& c : sum)
        {
            c *= inv;
        }
        return sum;
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const motion base = read_motion(v);
        const bool blur = v.toggle(p::motion_blur);
        const double blur_length = v.scalar(p::mo_blur_length);
        const auto mode = static_cast<core::sample::wrap>(v.choice(p::wrap));

        depth_field z;
        const bool show_depth = v.choice(p::show) == 1;
        if (args.background != nullptr || show_depth)
        {
            z.z = core::zdepth::depth(args, v.choice(p::z_buffer_type) == 1, v.choice(p::zbuffer_use) == 1);
            z.near = v.scalar(p::near_depth);
            z.span = v.scalar(p::far_depth) - z.near;
            z.parallax = args.background != nullptr ? v.scalar(p::parallax) : 0.0;
            z.mode = mode;
        }
        if (show_depth)
        {
            // the depth as the parallax reads it, after Near Depth and Far Depth
            const core::image& d = z.z.view();
            core::parallel::for_pixels(args.dst.bounds, [&](int x, int y) {
                float* o = args.dst.at(x, y);
                std::fill_n(o, 3, d.bounds.contains(x, y) ? static_cast<float>(z.remap(*d.at(x, y))) : 0.0f);
                o[3] = 1.0f;
            });
            return;
        }
        const double max_scale = z.on() ? std::max(1.0, std::abs(z.scale(1.0))) : 1.0;

        const std::array<double, 3> channel_amp{v.scalar(p::red_amplitude), v.scalar(p::green_amplitude),
                                                v.scalar(p::blue_amplitude)};
        const std::array<double, 3> channel_phase{v.scalar(p::red_phase), v.scalar(p::green_phase),
                                                  v.scalar(p::blue_phase)};
        const bool per_channel = std::ranges::any_of(channel_amp, [](double a) { return a != 1.0; }) ||
                                 std::ranges::any_of(channel_phase, [](double ph) { return ph != 0.0; }) ||
                                 v.scalar(p::rgb_randomness) != 0.0;

        std::array<pass, 3> passes{};
        const int pass_count = per_channel ? 3 : 1;
        for (int c = 0; c < pass_count; ++c)
        {
            motion m = base;
            if (per_channel)
            {
                m.amplitude *= channel_amp[c];
                m.phase += channel_phase[c];
                m.extra_amp = v.scalar(p::rgb_randomness);
                m.extra_seed = static_cast<std::uint32_t>(c + 1);
                m.extra_freq = v.scalar(p::rgb_frequency);
            }
            passes[c] = make_pass(m, args, blur, blur_length, max_scale);
        }

        const core::image& dst = args.dst;
        core::parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                const double ny = args.geometry.to_ny(y + 0.5);
                for (int x = dst.bounds.x0; x < dst.bounds.x1; ++x)
                {
                    const double nx = args.geometry.to_nx(x + 0.5);
                    float* d = dst.at(x, y);
                    if (!per_channel)
                    {
                        const auto px = warp(args, passes[0], z, nx, ny, mode);
                        std::copy(px.begin(), px.end(), d);
                        continue;
                    }
                    // each channel follows its own path; alpha is the largest of the three so no premultiplied
                    // channel exceeds it
                    float alpha = 0.0f;
                    for (int c = 0; c < 3; ++c)
                    {
                        const auto px = warp(args, passes[c], z, nx, ny, mode);
                        d[c] = px[c];
                        alpha = std::max(alpha, px[3]);
                    }
                    d[3] = alpha;
                }
            }
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_shake",
            .name = "f_shake",
            .category = "Functional Distort",
            .description = "Shakes the clip over time with repeatable random and periodic translation, zoom and tilt, "
                           "with optional parallax from a depth map layer.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "Depth Map",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::shake
