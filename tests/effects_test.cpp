#include "core/blur.hpp"
#include "core/bokeh.hpp"
#include "core/buffer.hpp"
#include "core/color.hpp"
#include "core/fft.hpp"
#include "core/finite.hpp"
#include "core/flare.hpp"
#include "core/noise.hpp"
#include "core/param_values.hpp"
#include "core/retime.hpp"
#include "core/sample.hpp"
#include "core/warp.hpp"
#include "effects/catalog.hpp"
#include "test_support.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <format>
#include <functional>
#include <limits>
#include <numbers>
#include <numeric>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace functional_fx_suite::tests::effects_test
{
    static core::buffer card(int w, int h)
    {
        core::buffer b(core::rect{0, 0, w, h}, 4);
        for (int y = 0; y < h; ++y)
        {
            for (int x = 0; x < w; ++x)
            {
                float* p = b.view().at(x, y);
                p[0] = static_cast<float>(x) / w;
                p[1] = static_cast<float>(y) / h;
                p[2] = (x / 8 + y / 8) % 2 == 0 ? 0.9f : 0.1f;
                p[3] = 1.0f;
            }
        }
        return b;
    }

    static core::buffer solid(core::rect r, float value)
    {
        core::buffer b(r, 4);
        std::fill_n(b.view().data, static_cast<std::size_t>(r.width()) * r.height() * 4, value);
        return b;
    }

    static std::span<const float> floats(const core::image& img)
    {
        return {img.data, static_cast<std::size_t>(img.bounds.width()) * img.bounds.height() * img.channels};
    }

    struct run_result
    {
        core::buffer out;
        double max_diff = 0; // against the source
        double sum_diff = 0; // signed, rgb only
    };

    // the source at another frame, as a test hands it to run()
    struct offset_frame
    {
        int offset = 0;
        core::image src;
    };

    // the offsets the last run() fetched, in order
    static std::vector<int> fetched;

    template <class Setup>
    static run_result run(std::string_view name, const core::image& src, Setup&& setup, double time = 0.5,
                          const core::image* mask = nullptr, std::span<const offset_frame> frames = {})
    {
        const core::effect& fx = *effects::catalog::find(name);
        core::param_values values(fx.params);
        setup(fx, values);
        run_result r{core::buffer(src.bounds, 4)};
        core::render_args args;
        args.src = src;
        args.dst = r.out.view();
        args.mask = mask;
        fetched.clear();
        args.frame_at = [frames](int offset) {
            fetched.push_back(offset);
            core::buffer b;
            const auto it = std::ranges::find(frames, offset, &offset_frame::offset);
            if (it != frames.end())
            {
                b = core::buffer::copy_of(it->src);
            }
            return b;
        };
        args.params = &values;
        args.geometry = centered_frame(src.bounds.width(), src.bounds.height());
        args.time = time;
        fx.render(args);
        check(std::set<int>(fetched.begin(), fetched.end()).size() == fetched.size(),
              std::format("{} fetches each frame offset at most once", name));
        for (int y = src.bounds.y0; y < src.bounds.y1; ++y)
        {
            for (int x = src.bounds.x0; x < src.bounds.x1; ++x)
            {
                for (int c = 0; c < 4; ++c)
                {
                    const double d = r.out.view().at(x, y)[c] - src.at(x, y)[c];
                    r.max_diff = std::max(r.max_diff, std::abs(d));
                    r.sum_diff += c < 3 ? d : 0.0;
                }
            }
        }
        return r;
    }

    static void set(const core::effect& fx, core::param_values& v, std::string_view name, double value)
    {
        const auto i =
            static_cast<std::size_t>(std::ranges::find(fx.params, name, &core::param::name) - fx.params.begin());
        v.set(i, {value, value, value});
        check(v.get(i)[0] == value, std::format("{}: test sets {} outside its range", fx.name, name));
    }

    static void param_tables()
    {
        for (const core::effect* fx : effects::catalog::all())
        {
            std::set<int> ids;
            std::set<std::string_view> names;
            for (const core::param& p : fx->params)
            {
                check(ids.insert(p.id).second, std::format("{}: duplicate id {}", fx->name, p.id));
                check(names.insert(p.name).second, std::format("{}: duplicate name {}", fx->name, p.name));
                if (p.kind == core::param_kind::scalar)
                {
                    check(p.min <= p.def[0] && p.def[0] <= p.max,
                          std::format("{}: {} default out of range", fx->name, p.name));
                    check(p.min <= p.slider_min && p.slider_max <= p.max,
                          std::format("{}: {} slider outside range", fx->name, p.name));
                }
                if (p.enable_param >= 0)
                {
                    check(fx->params[p.enable_param].kind == core::param_kind::choice,
                          std::format("{}: {} enabled by a non-choice", fx->name, p.name));
                }
            }
            check(fx->output_bounds == nullptr || fx->reads_outside,
                  std::format("{}: grows the layer without reading outside the output", fx->name));
        }
    }

    static void identities()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};

        check(run("f_tint", src.view(), none).max_diff < 1e-5, "f_tint defaults are identity");
        check(run("f_shake", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "amplitude", 0.0);
                  }).max_diff < 1e-5,
              "f_shake with zero amplitude is identity");
        check(run("f_rays", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "threshold", 10.0);
                  }).max_diff < 1e-5,
              "f_rays above every value is identity");
        for (const std::string_view name : {"f_glow", "f_ultraglow", "f_glowaura", "f_glowrings", "f_glint"})
        {
            check(run(name, src.view(),
                      [](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "threshold", 10.0);
                      }).max_diff < 1e-5,
                  std::format("{} above every value is identity", name));
        }
        check(run("f_glowdark", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "threshold", 0.0);
                  }).max_diff < 1e-5,
              "f_glowdark with zero threshold is identity");
    }

    static void glows()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        for (const std::string_view name : {"f_glow", "f_ultraglow", "f_glowrings", "f_glint"})
        {
            const double a = run(name, src.view(), none).sum_diff;
            check(a > 1.0, std::format("{} brightens by default", name));
            check(a == run(name, src.view(), none).sum_diff, std::format("{} is repeatable", name));
        }
        for (const std::string_view name : {"f_glow", "f_ultraglow", "f_glowaura", "f_glowdark", "f_glowrings"})
        {
            const auto show = [](const core::effect& fx, core::param_values& v) { set(fx, v, "show", 1.0); };
            check(std::abs(run(name, src.view(), show).out.view().at(5, 5)[3] - 1.0f) < 1e-6,
                  std::format("{} Show Threshold is opaque", name));
        }
        check(run("f_glowaura", src.view(), none).max_diff > 0.05, "f_glowaura draws an aura by default");
        check(run("f_glowaura", src.view(), none, 0.0).sum_diff != run("f_glowaura", src.view(), none, 0.5).sum_diff,
              "f_glowaura phase moves over time");
        check(run("f_glowdark", src.view(), none).sum_diff < -1.0, "f_glowdark darkens by default");
        check(run("f_ultraglow", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "edge_detect", 1.0);
                      set(fx, v, "atmosphere", 1.0);
                      set(fx, v, "glow_bias", 2.0);
                  }).sum_diff > 1.0,
              "f_ultraglow edges, atmosphere and bias render");
        check(run("f_ultraglow", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "atmosphere", 1.0);
                      set(fx, v, "apply_pre_glow", 1.0);
                      set(fx, v, "glow_bias", -2.0);
                  }).max_diff > 0.0,
              "f_ultraglow pre-glow atmosphere and negative bias render");
        check(run("f_glint", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "hue_shift", 0.3);
                      set(fx, v, "blur_glint", 0.05);
                  }).sum_diff > 1.0,
              "f_glint hue shift and blur render");
        for (int mode = 0; mode < 5; ++mode)
        {
            check(run("f_glow", src.view(),
                      [mode](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "combine", mode);
                          set(fx, v, "light_background", 0.5);
                          set(fx, v, "glow_under_source", 0.5);
                      }).max_diff > 0.0,
                  std::format("f_glow combine {} renders", mode));
        }

        // reflected edges keep a flat image flat; transparent edges fade it
        const core::buffer flat = solid(core::rect{0, 0, 32, 32}, 0.5f);
        core::blur::gaussian(flat.view(), 6.0, 6.0, core::blur::edge::reflect);
        check(std::abs(flat.view().at(0, 0)[0] - 0.5f) < 1e-5, "reflected blur keeps edges");
        core::blur::gaussian(flat.view(), 6.0, 6.0);
        check(flat.view().at(0, 0)[0] < 0.4f, "transparent blur fades edges");

        const core::color::rgb c{0.8f, 0.3f, 0.1f};
        const core::color::rgb turned = core::color::hue_shift_preserve_luma(c, 1.0f);
        check(std::abs(turned[0] - c[0]) + std::abs(turned[1] - c[1]) + std::abs(turned[2] - c[2]) < 1e-4,
              "a full hue turn is identity");
        const core::color::rgb shifted = core::color::hue_shift_preserve_luma(c, 0.4f);
        check(std::abs(core::color::sat_luma(shifted) - core::color::sat_luma(c)) < 1e-4 && shifted[2] > c[2],
              "hue shift moves the hue and keeps luma");
    }

    static void tones_and_edges()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto mix = [](const core::effect& fx, core::param_values& v) { set(fx, v, "mix_with_source", 1.0); };

        check(run("f_hotspots", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "threshold", 0.0);
                  }).max_diff < 1e-5,
              "f_hotspots with zero threshold is identity");
        check(run("f_hotspots", src.view(), none).sum_diff < -1.0, "f_hotspots keeps only the bright areas");
        check(run("f_duotone", src.view(), mix).max_diff < 1e-5, "f_duotone fully mixed with the source is identity");
        check(run("f_tritone", src.view(), mix).max_diff < 1e-5, "f_tritone fully mixed with the source is identity");
        check(run("f_badcolors", src.view(), none).max_diff < 1e-6, "f_badcolors passes legal colors through");
        check(run("f_badcolors", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "max", 0.5);
                  }).max_diff > 0.5,
              "f_badcolors flags colors above Max");
        check(run("f_vignette", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "opacity", 0.0);
                  }).max_diff < 1e-5,
              "f_vignette with zero opacity is identity");
        const run_result vignette = run("f_vignette", src.view(), none);
        check(vignette.sum_diff < -1.0 && std::abs(vignette.out.view().at(32, 24)[0] - src.view().at(32, 24)[0]) < 1e-5,
              "f_vignette darkens the border and keeps the centre");
        check(run("f_vignette", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "blur_amount", 1.0);
                      set(fx, v, "opacity", 0.0);
                  }).max_diff > 0.05,
              "f_vignette blurs the border");

        // the default ramps map an opaque gray to its own level
        core::buffer gray(core::rect{0, 0, 16, 16}, 4);
        for (int i = 0; i < 16 * 16 * 4; ++i)
        {
            gray.view().data[i] = i % 4 == 3 ? 1.0f : 0.3f;
        }
        const auto black_to_white = [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "color0", 0.0);
            set(fx, v, "color1", 1.0);
        };
        check(std::abs(run("f_duotone", gray.view(), black_to_white).out.view().at(3, 3)[2] - 0.3f) < 1e-5,
              "f_duotone black to white ramp keeps gray levels");
        check(std::abs(run("f_tritone", gray.view(), none).out.view().at(3, 3)[2] - 0.3f) < 1e-5,
              "f_tritone default ramp keeps gray levels");

        // a step from black to white: the edge strength is (right - left) x scale x 0.05 x width
        core::buffer step(core::rect{0, 0, 64, 16}, 4);
        for (int y = 0; y < 16; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                float* q = step.view().at(x, y);
                std::fill_n(q, 3, x >= 32 ? 1.0f : 0.0f);
                q[3] = 1.0f;
            }
        }
        const auto sharp = [](int style) {
            return [style](const core::effect& fx, core::param_values& v) {
                set(fx, v, "edge_smooth", 0.0);
                set(fx, v, "style", style);
            };
        };
        for (int style = 0; style < 3; ++style)
        {
            const run_result e = run("f_edgedetect", step.view(), sharp(style));
            const float expected = style == 1 ? 0.0f : 0.1f * 0.05f * 64.0f;
            check(std::abs(e.out.view().at(31, 8)[0] - expected) < 1e-4 && std::abs(e.out.view().at(10, 8)[0]) < 1e-6,
                  std::format("f_edgedetect style {} edge strength", style));
        }
        check(run("f_edgedetect", src.view(), none).max_diff > 0.1, "f_edgedetect finds edges in the card");
        const run_result colorized =
            run("f_edgecolorize", step.view(),
                [](const core::effect& fx, core::param_values& v) { set(fx, v, "edge_smooth", 0.0); });
        check(std::abs(colorized.out.view().at(31, 8)[0] - 0.5f * 0.32f) < 1e-4 &&
                  std::abs(colorized.out.view().at(10, 8)[0]) < 1e-6,
              "f_edgecolorize colors a left-facing edge with Left");

        const double rays = run("f_edgerays", src.view(), none).sum_diff;
        check(rays > 1.0, "f_edgerays brightens by default");
        check(rays == run("f_edgerays", src.view(), none).sum_diff, "f_edgerays is repeatable");
        for (int show = 1; show < 3; ++show)
        {
            const auto shown = [show](const core::effect& fx, core::param_values& v) { set(fx, v, "show", show); };
            check(run("f_edgerays", src.view(), shown).out.view().at(5, 5)[3] == 1.0f,
                  std::format("f_edgerays show {} is opaque", show));
        }
        check(run("f_edgerays", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "enable_dark_rays", 1.0);
                      set(fx, v, "rays_color", 0.0);
                  }).sum_diff < -1.0,
              "f_edgerays dark rays darken");
    }

    static void stylize()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto mix = [](const core::effect& fx, core::param_values& v) { set(fx, v, "mix_with_source", 1.0); };

        check(run("f_mosaic", src.view(), mix).max_diff < 1e-6, "f_mosaic fully mixed with the source is identity");
        const run_result mosaic = run("f_mosaic", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "pixel_frequency", 8.0);
        });
        check(mosaic.max_diff > 0.05 && mosaic.out.view().at(1, 1)[0] == mosaic.out.view().at(6, 6)[0] &&
                  mosaic.out.view().at(1, 1)[0] != mosaic.out.view().at(9, 1)[0],
              "f_mosaic fills each cell with one color");

        // with flat lines the dark and light halves average back to the source
        check(run("f_scanlines", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "lines_sharpness", 0.0);
                  }).max_diff < 1e-5,
              "f_scanlines with zero sharpness is identity");
        check(run("f_scanlines", src.view(), none).max_diff > 0.1, "f_scanlines draws lines by default");

        const core::buffer white = solid(core::rect{0, 0, 32, 24}, 1.0f);
        core::buffer black = solid(core::rect{0, 0, 32, 24}, 0.0f);
        for (int i = 3; i < 32 * 24 * 4; i += 4)
        {
            black.view().data[i] = 1.0f;
        }
        for (const std::string_view name : {"f_halftone", "f_halftonecolor"})
        {
            check(run(name, white.view(), none).max_diff < 1e-6, std::format("{} keeps white white", name));
            check(run(name, black.view(), none).max_diff < 1e-6, std::format("{} keeps black black", name));
            check(run(name, src.view(), none).max_diff > 0.5, std::format("{} draws dots", name));
        }

        check(run("f_flicker", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "amplitude", 0.0);
                  }).max_diff < 1e-6,
              "f_flicker with zero amplitude is identity");
        check(run("f_flicker", src.view(), none, 0.5).sum_diff != run("f_flicker", src.view(), none, 0.9).sum_diff,
              "f_flicker changes over time");
        for (const double time : {0.1, 0.3, 0.5, 0.7, 0.9})
        {
            const auto direction = [](double d) {
                return [d](const core::effect& fx, core::param_values& v) { set(fx, v, "direction", d); };
            };
            check(run("f_flicker", src.view(), direction(1.0), time).sum_diff >= 0.0,
                  "f_flicker Brighter never darkens");
            check(run("f_flicker", src.view(), direction(2.0), time).sum_diff <= 0.0,
                  "f_flicker Darker never brightens");
        }

        check(run("f_jpegdamage", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "quality", 1.0);
                  }).max_diff < 0.02,
              "f_jpegdamage at full quality is near identity");
        check(run("f_jpegdamage", src.view(), none).max_diff > 0.05, "f_jpegdamage compresses by default");
        const auto errors = [](const core::effect& fx, core::param_values& v) { set(fx, v, "error_rate", 1.0); };
        const double damaged = run("f_jpegdamage", src.view(), errors).sum_diff;
        check(damaged == run("f_jpegdamage", src.view(), errors).sum_diff &&
                  damaged != run("f_jpegdamage", src.view(), errors, 2.0).sum_diff,
              "f_jpegdamage errors are repeatable and jitter over frames");

        check(run("f_pixelsort", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "threshold", 2.0);
                  }).max_diff < 1e-6,
              "f_pixelsort with nothing above the threshold is identity");
        // hard mask and no restarts: every row is only permuted
        for (int style = 0; style < 3; ++style)
        {
            const run_result sorted =
                run("f_pixelsort", src.view(), [style](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "style", style);
                    set(fx, v, "soften_threshold_mask", 0.0);
                    set(fx, v, "randomly_restart_sort", 0.0);
                });
            check(sorted.max_diff > 0.1 && std::abs(sorted.sum_diff) < 1e-2,
                  std::format("f_pixelsort style {} only reorders pixels", style));
        }
        const auto layers = [](double pixel, double wavy, double horizontal) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "pixel_strength", pixel);
                set(fx, v, "wavy_strength", wavy);
                set(fx, v, "horizontal_strength", horizontal);
                set(fx, v, "pixel_frame_shift", 0.0);
                set(fx, v, "wavy_frame_shift", 0.0);
                set(fx, v, "horizontal_frame_shift", 0.0);
                set(fx, v, "block_size", 0.125); // 8 px on the 64 px card, on the grid centred on the frame
                set(fx, v, "block_rel_height", 1.0);
            };
        };
        check(run("f_digitize", src.view(), layers(0, 0, 0)).max_diff < 1e-6,
              "f_digitize with every layer off is identity");
        const run_result blocks = run("f_digitize", src.view(), layers(1, 0, 0));
        check(blocks.max_diff > 0.05 && blocks.out.view().at(1, 1)[0] == blocks.out.view().at(6, 6)[0] &&
                  blocks.out.view().at(1, 1)[0] != blocks.out.view().at(9, 1)[0],
              "f_digitize fills each block with one color");
        for (const auto& [lines, label] :
             {std::pair{layers(0, 1, 0), "wavy"}, std::pair{layers(0, 0, 1), "horizontal"}})
        {
            const run_result r = run("f_digitize", src.view(), lines);
            bool brighter = true;
            for (int y = 0; y < 48; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        brighter = brighter && r.out.view().at(x, y)[c] >= src.view().at(x, y)[c] - 1e-6f;
                    }
                }
            }
            check(brighter && r.sum_diff > 0.1, std::format("f_digitize {} lines only brighten", label));
        }
        const core::effect& digitize = *effects::catalog::find("f_digitize");
        core::param_values shifted(digitize.params);
        check(digitize.offsets(shifted, 5) == std::vector<int>{1}, "f_digitize reads the next frame by default");
        set(digitize, shifted, "pixel_strength", 0.0);
        set(digitize, shifted, "wavy_strength", 0.0);
        set(digitize, shifted, "horizontal_strength", 0.0);
        check(digitize.offsets(shifted, 5).empty(), "f_digitize reads no frames for layers that are off");
        const core::buffer next = solid(src.view().bounds, 0.6f);
        const std::array<offset_frame, 1> ahead{{{1, next.view()}}};
        check(run("f_digitize", src.view(), none, 0.5, nullptr, ahead).sum_diff !=
                  run("f_digitize", src.view(), none).sum_diff,
              "f_digitize builds its layers from the shifted frame");

        {
            // hard mask and no restarts, so only the range and the runs decide what moves
            const auto hard = [](auto more) {
                return [more](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "soften_threshold_mask", 0.0);
                    set(fx, v, "randomly_restart_sort", 0.0);
                    more(fx, v);
                };
            };
            core::buffer bright = core::buffer::copy_of(src.view());
            for (int i = 0; i < 64 * 48; ++i)
            {
                for (int c = 0; c < 3; ++c)
                {
                    bright.view().data[(i * 4) + c] *= 4.0f;
                }
            }
            const run_result over = run("f_pixelsort", bright.view(), hard(none));
            // the bottom row is above 1 everywhere
            bool row_moved = false;
            for (int x = 0; x < 64; ++x)
            {
                row_moved = row_moved || std::abs(over.out.view().at(x, 47)[0] - bright.view().at(x, 47)[0]) > 0.1f;
            }
            check(row_moved && std::abs(over.sum_diff) < 1e-1, "f_pixelsort sorts overbright pixels by default");
            check(run("f_pixelsort", src.view(), hard([](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "sort_direction", 0.0);
                          set(fx, v, "threshold", -1.0);
                      })).max_diff < 1e-6,
                  "f_pixelsort sorting outside a range holding everything is identity");
            const auto low_half = [](double group_by) {
                return [group_by](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "threshold", 0.0);
                    set(fx, v, "threshold_high", 0.5);
                    set(fx, v, "group_by", group_by);
                };
            };
            check(run("f_pixelsort", src.view(), hard(low_half(0.0))).max_diff > 0.1 &&
                      run("f_pixelsort", src.view(), hard(low_half(11.0))).max_diff < 1e-6,
                  "f_pixelsort Group By picks the channel the range tests");
            core::buffer holes = core::buffer::copy_of(src.view());
            for (int y = 0; y < 48; ++y)
            {
                for (int x = 1; x < 64; x += 2)
                {
                    std::fill_n(holes.view().at(x, y), 4, 0.0f);
                }
            }
            const auto everything = [](bool transparent) {
                return [transparent](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "threshold", -1.0);
                    set(fx, v, "sort_transparent", transparent ? 1.0 : 0.0);
                };
            };
            check(run("f_pixelsort", holes.view(), hard(everything(false))).max_diff < 1e-6 &&
                      run("f_pixelsort", holes.view(), hard(everything(true))).max_diff > 0.1,
                  "f_pixelsort sorts transparent pixels only with Sort Transparent");
        }
        check(run("f_pixelsort", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "reveal", 0.0);
                  }).max_diff < 1e-6,
              "f_pixelsort with nothing revealed is identity");
        check(run("f_pixelsort", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "edge_threshold", 0.0);
                      set(fx, v, "randomly_restart_sort", 0.0);
                  }).max_diff < 1e-6,
              "f_pixelsort splitting at every jump leaves only equal runs");
        for (int mode = 0; mode < 3; ++mode)
        {
            const run_result half =
                run("f_pixelsort", src.view(), [mode](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "reveal_mode", mode);
                    set(fx, v, "reveal", 0.5);
                    set(fx, v, "soften_threshold_mask", 0.0);
                    set(fx, v, "randomly_restart_sort", 0.0);
                });
            check(half.max_diff > 0.05 && std::abs(half.sum_diff) < 1e-2,
                  std::format("f_pixelsort reveal mode {} half way only reorders pixels", mode));
        }
    }

    static void damage()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto changed_over_time = [&](std::string_view name) {
            double total = 0.0;
            for (double t = 0.0; t < 2.0; t += 0.125)
            {
                total += run(name, src.view(), none, t).max_diff;
            }
            return total > 0.1;
        };

        // with Time Intensity 0 no stage ever blinks on
        check(run("f_digitaldamage", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "time_intensity", 0.0);
                  }).max_diff < 1e-6,
              "f_digitaldamage with Time Intensity 0 is identity");
        check(changed_over_time("f_digitaldamage"), "f_digitaldamage damages some frames by default");
        check(run("f_digitaldamage", src.view(), none, 1.25).sum_diff ==
                  run("f_digitaldamage", src.view(), none, 1.25).sum_diff,
              "f_digitaldamage is repeatable");

        // Brights Noise alone, in every row of a frame that is all brights
        {
            const auto brights = [&](const core::image& frame, double saturation, bool invert, double contrast = 0.0) {
                return run("f_digitaldamage", frame,
                           [saturation, invert, contrast](const core::effect& fx, core::param_values& v) {
                               for (const char* stage : {"shift", "pixelate", "block_noise", "invert"})
                               {
                                   set(fx, v, stage, 0.0);
                               }
                               set(fx, v, "brights_always", 1.0);
                               set(fx, v, "brights_band_threshold", -1.0);
                               set(fx, v, "brights_saturation", saturation);
                               set(fx, v, "brights_invert", invert ? 1.0 : 0.0);
                               set(fx, v, "brights_contrast", contrast);
                           });
            };
            // largest |f(a, b)| over the pixels of two outputs
            const auto worst = [](const run_result& r1, const run_result& r2, auto&& f) {
                double e = 0.0;
                const core::image o1 = r1.out.view();
                const core::image o2 = r2.out.view();
                for (int y = o1.bounds.y0; y < o1.bounds.y1; ++y)
                {
                    for (int x = o1.bounds.x0; x < o1.bounds.x1; ++x)
                    {
                        e = std::max(e, std::abs(static_cast<double>(f(o1.at(x, y), o2.at(x, y)))));
                    }
                }
                return e;
            };
            const auto gray_error = [](const float* p, const float*) {
                return std::max(std::abs(p[0] - p[1]), std::abs(p[1] - p[2]));
            };
            const core::buffer white = solid(src.view().bounds, 1.0f);
            const run_result rainbow = brights(white.view(), 1.0, false);
            const run_result mono = brights(white.view(), 0.0, false);
            check(rainbow.max_diff > 0.1 && worst(rainbow, rainbow, gray_error) > 0.1,
                  "f_digitaldamage Brights Noise is colored by default");
            check(mono.max_diff > 0.1 && worst(mono, mono, gray_error) == 0.0,
                  "f_digitaldamage Brights Saturation 0 is gray");
            check(worst(rainbow, brights(white.view(), 0.999999, false),
                        [](const float* p, const float* q) {
                            return std::max({std::abs(p[0] - q[0]), std::abs(p[1] - q[1]), std::abs(p[2] - q[2])});
                        }) < 1e-4,
                  "f_digitaldamage Brights Saturation is continuous at its default");
            for (const double saturation : {0.0, 1.0})
            {
                const run_result plain = brights(white.view(), saturation, false);
                const run_result inverted = brights(white.view(), saturation, true);
                const double error = worst(plain, inverted, [](const float* p, const float* q) {
                    return std::max({std::abs(1.0f - p[0] - q[0]), std::abs(1.0f - p[1] - q[1]),
                                     std::abs(1.0f - p[2] - q[2]), std::abs(p[3] - q[3])});
                });
                check(error < 1e-6,
                      std::format("f_digitaldamage Brights Invert at Saturation {} inverts the noise color only",
                                  saturation));
            }
            // full contrast leaves only 0 and 1, and gray noise is then only black or white
            for (const double saturation : {0.0, 1.0})
            {
                const run_result r = brights(white.view(), saturation, false, 1.0);
                const double between = worst(r, r, [](const float* p, const float*) {
                    return std::max(
                        {std::min(p[0], 1.0f - p[0]), std::min(p[1], 1.0f - p[1]), std::min(p[2], 1.0f - p[2])});
                });
                check(
                    r.max_diff > 0.1 && between == 0.0 && (saturation != 0.0 || worst(r, r, gray_error) == 0.0),
                    std::format("f_digitaldamage Brights Contrast 1 at Saturation {} leaves only 0 and 1", saturation));
            }
            check(worst(rainbow, brights(white.view(), 1.0, false, 1e-6),
                        [](const float* p, const float* q) {
                            return std::max({std::abs(p[0] - q[0]), std::abs(p[1] - q[1]), std::abs(p[2] - q[2])});
                        }) < 1e-4,
                  "f_digitaldamage Brights Contrast is continuous at its default");
            // oversaturated, inverted noise over a premultiplied 0.7 alpha white stays in 0..alpha
            const core::buffer faded = solid(src.view().bounds, 0.7f);
            for (const double saturation : {3.0, -2.0})
            {
                const run_result r = brights(faded.view(), saturation, true);
                const double outside = worst(r, r, [](const float* p, const float*) {
                    return std::max({-p[0], -p[1], -p[2], p[0] - p[3], p[1] - p[3], p[2] - p[3], 0.0f});
                });
                check(r.max_diff > 0.1 && outside == 0.0,
                      std::format("f_digitaldamage Brights Invert at Saturation {} stays premultiplied", saturation));
            }
            // full contrast over the 0.7 alpha white snaps to 0 or alpha, with or without Invert
            for (const bool invert : {false, true})
            {
                const run_result r = brights(faded.view(), 0.0, invert, 1.0);
                const double off = worst(r, r, [](const float* p, const float*) {
                    return std::max({std::min(p[0], p[3] - p[0]), std::min(p[1], p[3] - p[1]),
                                     std::min(p[2], p[3] - p[2]), std::abs(p[3] - 0.7f)});
                });
                check(r.max_diff > 0.1 && off == 0.0,
                      std::format("f_digitaldamage Brights Contrast 1 {} snaps to 0 or alpha",
                                  invert ? "with Invert" : "without Invert"));
            }
        }

        // no reception and flat scan lines leave only the dissolve(darks, lights, 0.5) identity
        for (int style = 0; style < 2; ++style)
        {
            const core::buffer gray = solid(src.view().bounds, 0.4f);
            check(run("f_tvdamage", (style == 0 ? src : gray).view(),
                      [style](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "style", style);
                          set(fx, v, "reception_master", 0.0);
                          set(fx, v, "scanlines", 0.0);
                      }).max_diff < 1e-5,
                  std::format("f_tvdamage style {} without reception is identity", style));
        }
        check(changed_over_time("f_tvdamage"), "f_tvdamage damages the picture by default");
        check(run("f_tvdamage", src.view(), none, 1.25).sum_diff == run("f_tvdamage", src.view(), none, 1.25).sum_diff,
              "f_tvdamage is repeatable");
        const run_result off = run("f_tvdamage", src.view(),
                                   [](const core::effect& fx, core::param_values& v) { set(fx, v, "turn_off", 1.0); });
        check(off.out.view().at(32, 24)[0] == 0.0f && off.out.view().at(3, 3)[1] == 0.0f,
              "f_tvdamage fully turned off is black");
        // Band Frequency 0 has no bands; it used to divide by zero and turn every row into NaN
        for (const double ff : {0.0, 1.0})
        {
            const run_result zero = run("f_tvdamage", src.view(), [ff](const core::effect& fx, core::param_values& v) {
                set(fx, v, "band_frequency", 0.0);
                set(fx, v, "fast_forward_amount", ff);
            });
            check(core::finite(zero.sum_diff) &&
                      zero.sum_diff == run("f_tvdamage", src.view(),
                                           [](const core::effect& fx, core::param_values& v) {
                                               set(fx, v, "fast_forward_amount", 0.0);
                                           })
                                           .sum_diff,
                  std::format("f_tvdamage Band Frequency 0 with Fast Forward {} draws no bands", ff));
        }

        check(run("f_filmdamage", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      for (const std::string_view name : {"grain_amp", "stain_density", "dust_density", "hairs",
                                                          "scratches", "vignette_darkness", "flicker"})
                      {
                          set(fx, v, name, 0.0);
                      }
                  }).max_diff < 1e-6,
              "f_filmdamage with every layer off is identity");
        check(changed_over_time("f_filmdamage"), "f_filmdamage damages the film by default");
        check(run("f_filmdamage", src.view(), none, 1.25).sum_diff ==
                  run("f_filmdamage", src.view(), none, 1.25).sum_diff,
              "f_filmdamage is repeatable");
        check(run("f_filmdamage", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "shake_amplitude", 1.0);
                      set(fx, v, "shake_always", 1.0);
                      set(fx, v, "defocus", 1.0);
                      set(fx, v, "grain_blur", 0.1);
                      set(fx, v, "grain_hold", 3.0);
                  }).max_diff > 0.05,
              "f_filmdamage shake, defocus and blurred grain render");
    }

    static void behaviour()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};

        check(run("f_shake", src.view(), none).max_diff > 0.05, "f_shake moves the image by default");
        // normal-style motion is continuous: nearby times give nearly the same frame
        for (double t = 0.0; t < 3.0; t += 0.0625)
        {
            const double near = std::abs(run("f_shake", src.view(), none, t).sum_diff -
                                         run("f_shake", src.view(), none, t + 1e-4).sum_diff);
            check(near < 1.0, std::format("f_shake is continuous at t={}", t));
        }
        const double a = run("f_shake", src.view(), none, 1.25).sum_diff;
        check(a == run("f_shake", src.view(), none, 1.25).sum_diff, "f_shake is repeatable");
        check(a != run(
                       "f_shake", src.view(),
                       [](const core::effect& fx, core::param_values& v) { set(fx, v, "seed", 3.0); }, 1.25)
                       .sum_diff,
              "f_shake seed changes the motion");
        check(run("f_shake", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "red_phase", 0.05);
                      set(fx, v, "motion_blur", 1.0);
                  }).max_diff > 0.0,
              "f_shake per-channel path with motion blur renders");
        for (int s = 1; s <= 2; ++s)
        {
            check(run("f_shake", src.view(),
                      [s](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "style", s);
                          set(fx, v, "stillness", 0.0);
                      }).max_diff > 0.0,
                  std::format("f_shake style {} renders", s));
        }

        check(run("f_rays", src.view(), none).sum_diff > 1.0, "f_rays brightens by default");
        check(run("f_rays", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "style", 1.0);
                  }).sum_diff < 0.0,
              "f_rays dark style darkens");
        check(run("f_rays", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "rays_res", 2.0);
                      set(fx, v, "blur_rays", 0.1);
                      set(fx, v, "atmosphere_amp", 0.5);
                      set(fx, v, "length_red", 2.0);
                  }).sum_diff > 0.0,
              "f_rays quarter res, blur, atmosphere and channel lengths render");

        check(run("f_tint", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "source_saturation", 0.0);
                  }).max_diff > 0.05,
              "f_tint desaturates");
    }

    static void masks()
    {
        const core::buffer src = card(64, 48);
        const core::buffer white = solid(src.view().bounds, 1.0f);
        const core::buffer black = solid(src.view().bounds, 0.0f);
        const auto tint_red = [](const core::effect& fx, core::param_values& v) {
            v.set(0, {1.0, 0.2, 0.2});
            set(fx, v, "blur_mask", 0.0);
        };
        const double unmasked = run("f_tint", src.view(), tint_red).sum_diff;
        check(std::abs(run("f_tint", src.view(), tint_red, 0.5, &white.view()).sum_diff - unmasked) < 1e-3,
              "white mask keeps the full effect");
        check(run("f_tint", src.view(), tint_red, 0.5, &black.view()).max_diff < 1e-6, "black mask removes the effect");

        for (int matte_type = 0; matte_type < 3; ++matte_type)
        {
            const auto matte = [matte_type](const core::effect& fx, core::param_values& v) {
                set(fx, v, "matte_type", matte_type);
            };
            check(run("f_rays", src.view(), matte, 0.5, &black.view()).max_diff < 1e-6,
                  std::format("f_rays black matte (type {}) blocks the rays", matte_type));
            check(std::abs(run("f_rays", src.view(), matte, 0.5, &white.view()).sum_diff -
                           run("f_rays", src.view(), matte).sum_diff) < 1e-3,
                  std::format("f_rays white matte (type {}) keeps the rays", matte_type));
        }
    }

    // an image whose bounds don't start at 0 (an OFX source offset upstream) renders the same, just moved
    static void offset_bounds()
    {
        const core::buffer base = card(64, 48);
        constexpr int DX = -9;
        constexpr int DY = -5;
        core::buffer moved(core::rect{DX, DY, 64 + DX, 48 + DY}, 4);
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                std::copy_n(base.view().at(x, y), 4, moved.view().at(x + DX, y + DY));
            }
        }
        for (const char* name : {"f_mosaic", "f_pixelsort"})
        {
            const core::effect& fx = *effects::catalog::find(name);
            const core::param_values values(fx.params);
            const auto render = [&](const core::image& src, double cx, double cy) {
                core::buffer out(src.bounds, 4);
                core::render_args args;
                args.src = src;
                args.dst = out.view();
                args.params = &values;
                args.geometry = core::frame{cx, cy, 64.0};
                fx.render(args);
                return out;
            };
            const core::buffer a = render(base.view(), 32.0, 24.0);
            const core::buffer b = render(moved.view(), 32.0 + DX, 24.0 + DY);
            bool same = true;
            for (int y = 0; y < 48 && same; ++y)
            {
                for (int x = 0; x < 64 && same; ++x)
                {
                    same = std::equal(a.view().at(x, y), a.view().at(x, y) + 4, b.view().at(x + DX, y + DY));
                }
            }
            check(same, std::format("{} renders an offset source the same, moved", name));
        }
    }

    static void edge_extends()
    {
        const core::buffer src = card(64, 48);
        check(run("f_edgeextend", src.view(), [](const core::effect&, core::param_values&) {}).max_diff == 0.0,
              "f_edgeextend defaults are identity");

        const core::effect& fx = *effects::catalog::find("f_edgeextend");
        core::param_values values(fx.params);
        set(fx, values, "expand_left", 16.0);
        set(fx, values, "expand_up", 6.5);
        const core::frame f = centered_frame(64, 48);
        const core::rect grown = fx.output_bounds(values, src.view().bounds, core::pixel_scale{});
        check(grown.x0 == -16 && grown.y0 == -7 && grown.x1 == 64 && grown.y1 == 48,
              "f_edgeextend grows left and up by whole pixels, rounding up");
        const core::rect half =
            fx.output_bounds(values, core::rect{0, 0, 32, 24}, core::pixel_scale{.x = 0.5, .y = 0.5});
        check(half.x0 == -8 && half.y0 == -4, "f_edgeextend scales its pixels with a downsampled render");
        core::buffer out(grown, 4);
        core::render_args args;
        args.src = src.view();
        args.dst = out.view();
        args.params = &values;
        args.geometry = f;
        fx.render(args);
        const auto same = [&](int x, int y, int sx, int sy) {
            return std::equal(out.view().at(x, y), out.view().at(x, y) + 4, src.view().at(sx, sy));
        };
        check(same(-16, -7, 0, 0) && same(-1, 20, 0, 20) && same(30, -1, 30, 0) && same(63, -7, 63, 0),
              "f_edgeextend stretches the edge pixels outward");
        check(same(0, 0, 0, 0) && same(40, 30, 40, 30), "f_edgeextend keeps the source inside");
    }

    // AE's output window outgrows the source when an earlier effect expands the layer, as Motion Tile does
    static void output_past_source()
    {
        const core::buffer src = card(64, 48);
        for (const core::effect* fx : effects::catalog::all())
        {
            core::param_values values(fx->params);
            const bool blurs_rays =
                std::ranges::find(fx->params, std::string_view("blur_rays"), &core::param::name) != fx->params.end();
            if (blurs_rays)
            {
                set(*fx, values, "blur_rays", 1.0);
            }
            core::buffer out(core::rect{-8, -4000, 72, 4048}, 4);
            core::render_args args;
            args.src = src.view();
            args.dst = out.view();
            args.frame_at = [](int) { return core::buffer{}; };
            args.params = &values;
            args.geometry = centered_frame(64, 48);
            args.time = 0.5;
            fx->render(args);
            // hosts hand over destinations full of old pixels, which mustn't show through
            core::buffer dirty = solid(out.view().bounds, 1e4f);
            args.dst = dirty.view();
            fx->render(args);
            check(std::ranges::equal(floats(out.view()), floats(dirty.view())),
                  std::format("{} writes every pixel of its output", fx->name));
            // nothing of the source in view
            const core::buffer beside(core::rect{100, 60, 120, 70}, 4);
            args.dst = beside.view();
            fx->render(args);
            const core::image none{src.view().data, core::rect{}, src.view().stride, 4};
            args.src = none;
            args.dst = dirty.view();
            fx->render(args);
            args.src = src.view();
            if (blurs_rays)
            {
                const float* far = out.view().at(30, -3990);
                check(std::all_of(far, far + 4, [](float c) { return c == 0.0f; }),
                      std::format("{} is clear far outside the source", fx->name));
            }
        }
    }

    static void samples()
    {
        const core::buffer img = solid(core::rect{2, 3, 6, 7}, 0.5f);
        const core::image& v = img.view();
        check(core::sample::nearest(v, 2.0, 3.0) == v.at(2, 3) && core::sample::nearest(v, 5.99, 6.99) == v.at(5, 6),
              "sample::nearest finds the pixel holding a position");
        check(core::sample::nearest(v, 6.0, 3.0) == nullptr && core::sample::nearest(v, 1.99, 3.0) == nullptr,
              "sample::nearest is null past each edge");
        check(core::sample::nearest(v, 1e30, -1e30) == nullptr, "sample::nearest is null for far positions");
    }

    static void warps()
    {
        const core::buffer src = card(64, 48);
        const core::buffer black = solid(src.view().bounds, 0.0f);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto zero = [](std::string_view param) {
            return [param](const core::effect& fx, core::param_values& v) { set(fx, v, param, 0.0); };
        };

        for (const auto& [name, param] :
             {std::pair{"f_distort", "amount"}, std::pair{"f_distortrgb", "amount"},
              std::pair{"f_distortchroma", "amount"}, std::pair{"f_warpfisheye", "amount"},
              std::pair{"f_warppuddle", "amplitude"}, std::pair{"f_warpchroma", "warp_amount"}})
        {
            check(run(name, src.view(), zero(param)).max_diff < 1e-5,
                  std::format("{} with zero {} is identity", name, param));
            check(run(name, src.view(), none).max_diff > 0.05, std::format("{} warps by default", name));
        }
        check(run("f_distortblur", src.view(), zero("blur_amount")).max_diff < 1e-5,
              "f_distortblur with no blur or warp is identity");
        check(run("f_distortblur", src.view(), none).max_diff > 0.05, "f_distortblur blurs by default");
        check(run("f_distort", src.view(), none, 0.5, &black.view()).max_diff < 1e-5,
              "f_distort black matte removes the warp");
        check(run("f_warppuddle", src.view(), none, 0.0).sum_diff !=
                  run("f_warppuddle", src.view(), none, 0.25).sum_diff,
              "f_warppuddle waves move over time");
        const run_result rgb = run("f_distortrgb", src.view(), none);
        check(rgb.out.view().at(20, 20)[3] == src.view().at(20, 20)[3], "f_distortrgb leaves alpha alone");

        const std::array<std::array<double, 3>, 3> primaries{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        const auto weights = core::warp::spectrum(8, primaries, false, 1.0);
        for (int c = 0; c < 3; ++c)
        {
            double sum = 0.0;
            for (const auto& w : weights)
            {
                sum += w[c];
            }
            check(std::abs(sum - 1.0) < 1e-5, std::format("default spectrum keeps channel {} at full weight", c));
        }

        // f_blurmocurves blurs along the motion of its own params between shutter open and close
        check(run("f_blurmocurves", src.view(), none).max_diff < 1e-5, "f_blurmocurves without motion is identity");
        const core::effect& curves = *effects::catalog::find("f_blurmocurves");
        core::param_values values(curves.params);
        core::buffer out(src.view().bounds, 4);
        core::render_args args;
        args.src = src.view();
        args.dst = out.view();
        args.params = &values;
        args.geometry = core::frame{32, 24, 64};
        args.time = 1.0;
        args.params_at = [&](double t) {
            core::param_values moved(curves.params);
            set(curves, moved, "rotate", (t - 1.0) * 240.0);
            return moved;
        };
        curves.render(args);
        double diff = 0.0;
        for (int x = 0; x < 64; ++x)
        {
            diff = std::max(diff, static_cast<double>(std::abs(out.view().at(x, 2)[2] - src.view().at(x, 2)[2])));
        }
        check(diff > 0.05, "f_blurmocurves blurs along animated rotation");
        // Shift 0.5 is a quarter of the frame width in xy units: 16 px here
        const auto shifted = [](bool blur_only) {
            return [blur_only](const core::effect& fx, core::param_values& v) {
                set(fx, v, "shift_x", 0.5);
                set(fx, v, "blur_only", blur_only ? 1.0 : 0.0);
            };
        };
        const run_result moved = run("f_blurmocurves", src.view(), shifted(false));
        check(std::abs(moved.out.view().at(40, 20)[0] - src.view().at(24, 20)[0]) < 1e-4f &&
                  std::abs(moved.out.view().at(40, 20)[2] - src.view().at(24, 20)[2]) < 1e-4f,
              "f_blurmocurves moves the clip by Shift");
        check(run("f_blurmocurves", src.view(), shifted(true)).max_diff < 1e-5,
              "f_blurmocurves Blur Only without motion leaves the clip in place");

        for (int mode = 0; mode < 2; ++mode)
        {
            check(run("f_zblur", src.view(),
                      [mode](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "layer_mode", mode);
                          set(fx, v, "focal_depth", 1.0);
                      }).max_diff < 1e-5,
                  std::format("f_zblur (mode {}) keeps the focal depth sharp", mode));
            check(run("f_zblur", src.view(),
                      [mode](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "layer_mode", mode);
                      }).max_diff > 0.05,
                  std::format("f_zblur (mode {}) blurs out of focus", mode));
        }
        const run_result zone =
            run("f_zblur", src.view(), [](const core::effect& fx, core::param_values& v) { set(fx, v, "show", 1.0); });
        check(std::abs(zone.out.view().at(5, 5)[0] - 0.6f * src.view().at(5, 5)[0]) < 1e-5,
              "f_zblur In Focus Zone darkens what is out of focus");

        check(run("f_tiltshift", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "blur_width", 0.0);
                  }).max_diff < 1e-5,
              "f_tiltshift without blur is identity");
        const auto tilt = [&](double shape, double angle = 0.0, double center = 0.0) {
            return run("f_tiltshift", src.view(), [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "blur_width", 1.0);
                set(fx, v, "shape", shape);
                set(fx, v, "angle", angle);
                set(fx, v, "center", center);
            });
        };
        const auto changed = [&](const run_result& r, int y, int x0, int x1) {
            double d = 0.0;
            for (int x = x0; x < x1; ++x)
            {
                for (int c = 0; c < 3; ++c)
                {
                    d = std::max(d, static_cast<double>(std::abs(r.out.view().at(x, y)[c] - src.view().at(x, y)[c])));
                }
            }
            return d;
        };
        const run_result band = tilt(0.0);
        check(changed(band, 24, 0, 64) < 1e-5 && changed(band, 2, 0, 64) > 0.05,
              "f_tiltshift keeps the band sharp and blurs away from it");
        const run_result circle = tilt(1.0);
        check(changed(circle, 24, 30, 34) < 1e-5 && changed(circle, 24, 0, 8) > 0.05,
              "f_tiltshift Radial keeps the centre sharp and blurs the sides");
        // clockwise like the other Rotate params: at 45 the band runs from top left to bottom right
        const run_result tilted = tilt(0.0, 45.0);
        check(changed(tilted, 34, 42, 43) < 1e-5 && changed(tilted, 14, 36, 48) > 0.05,
              "f_tiltshift Angle turns the band clockwise");
        // Center 0.25 is a quarter frame width right and up: pixel (48, 8)
        const run_result moved_circle = tilt(1.0, 0.0, 0.25);
        check(changed(moved_circle, 8, 47, 49) < 1e-5 && changed(moved_circle, 24, 28, 36) > 0.05,
              "f_tiltshift Radial follows Center");
        const run_result tilt_zone = run(
            "f_tiltshift", src.view(), [](const core::effect& fx, core::param_values& v) { set(fx, v, "show", 1.0); });
        check(std::abs(tilt_zone.out.view().at(5, 2)[0] - 0.6f * src.view().at(5, 2)[0]) < 1e-5,
              "f_tiltshift In Focus Zone darkens what is out of focus");

        // the FFT against a direct DFT on a length with every radix
        const core::fft::plan plan(60);
        std::vector<core::fft::complex> signal(60);
        std::vector<core::fft::complex> spectrum(60);
        for (int i = 0; i < 60; ++i)
        {
            signal[static_cast<std::size_t>(i)] = {std::sin(static_cast<float>(i) * 0.37f),
                                                   std::cos(static_cast<float>(i) * 1.1f)};
        }
        plan.run(signal, spectrum, false);
        double dft_err = 0.0;
        for (int k = 0; k < 60; ++k)
        {
            std::complex<double> sum{};
            for (int i = 0; i < 60; ++i)
            {
                sum += std::complex<double>(signal[static_cast<std::size_t>(i)]) *
                       std::polar(1.0, -2.0 * std::numbers::pi * i * k / 60.0);
            }
            dft_err = std::max(dft_err, std::abs(sum - std::complex<double>(spectrum[static_cast<std::size_t>(k)])));
        }
        check(dft_err < 1e-3, "fft matches a direct DFT");
        check(core::fft::good_size(61) == 64 && core::fft::good_size(1001) == 1024, "fft good sizes");

        // a centred one-pixel kernel leaves the image alone
        core::buffer delta(core::rect{-1, -1, 2, 2}, 1);
        *delta.view().at(0, 0) = 1.0f;
        const core::buffer convolved = card(64, 48);
        core::fft::convolve(convolved.view(), delta.view(), core::fft::edge::transparent);
        double conv_err = 0.0;
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                for (int c = 0; c < 4; ++c)
                {
                    conv_err = std::max(
                        conv_err, static_cast<double>(std::abs(convolved.view().at(x, y)[c] - src.view().at(x, y)[c])));
                }
            }
        }
        check(conv_err < 1e-5, "fft convolution with a delta is identity");

        for (int sides : {0, 3, 6})
        {
            const core::buffer k = core::bokeh::kernel({.radius_x = 6.5,
                                                        .radius_y = 4.0,
                                                        .sides = sides,
                                                        .pointiness = 1.0,
                                                        .rotate = 10.0,
                                                        .bokeh = 0.5,
                                                        .noise_amp = 0.3});
            const core::image& kv = k.view();
            const float total = std::accumulate(kv.data, kv.data + (kv.bounds.width() * kv.bounds.height()), 0.0f);
            check(std::abs(total - 1.0f) < 1e-4 && kv.bounds.width() % 2 == 1 && kv.bounds.height() % 2 == 1,
                  std::format("bokeh kernel ({} sides) is odd sized and sums to 1", sides));
        }

        for (int mode = 0; mode < 2; ++mode)
        {
            check(run("f_zdefocus", src.view(),
                      [mode](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "layer_mode", mode);
                          set(fx, v, "focal_depth", 1.0);
                      }).max_diff < 1e-5,
                  std::format("f_zdefocus (mode {}) keeps the focal depth sharp", mode));
            check(run("f_zdefocus", src.view(),
                      [mode](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "layer_mode", mode);
                          set(fx, v, "shape", 4.0);
                      }).max_diff > 0.05,
                  std::format("f_zdefocus (mode {}) defocuses out of focus", mode));
        }
        const core::buffer gray = solid(core::rect{0, 0, 64, 48}, 0.4f);
        for (int edge = 0; edge < 3; ++edge)
        {
            const run_result flat =
                run("f_zdefocus", gray.view(),
                    [edge](const core::effect& fx, core::param_values& v) { set(fx, v, "edge_mode", edge); });
            const float* corner = flat.out.view().at(0, 0);
            const float* middle = flat.out.view().at(32, 24);
            check(std::abs(middle[0] - 0.4f) < 1e-4 &&
                      (edge == 0 ? corner[0] < 0.35f : std::abs(corner[0] - 0.4f) < 1e-4),
                  std::format("f_zdefocus (edge {}) keeps a flat image flat inside the frame", edge));
        }
        const run_result plain = run("f_zdefocus", src.view(), [](const core::effect&, core::param_values&) {});
        const run_result boosted = run("f_zdefocus", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "boost_highlights", 1.0);
            set(fx, v, "highlight_threshold", 0.5);
        });
        check(boosted.sum_diff > plain.sum_diff + 1.0, "f_zdefocus Boost Highlights brightens");
        const run_result shape = run("f_zdefocus", src.view(),
                                     [](const core::effect& fx, core::param_values& v) { set(fx, v, "show", 2.0); });
        check(std::abs(shape.out.view().at(32, 24)[0] - 1.0f) < 1e-5 && shape.out.view().at(0, 0)[0] == 0.0f,
              "f_zdefocus Show Shape draws the lens at the frame centre");
        check(run("f_heatdistortion", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "distortion", 0.0);
                      set(fx, v, "diffusion", 0.0);
                  }).max_diff < 1e-6,
              "f_heatdistortion with no distortion or diffusion is identity");
        check(run("f_heatdistortion", src.view(), zero("distortion")).max_diff > 0.01,
              "f_heatdistortion Diffusion blurs without distortion");
        const auto warped = [](const core::effect& fx, core::param_values& v) { set(fx, v, "distortion", 0.02); };
        const run_result now = run("f_heatdistortion", src.view(), warped);
        check(now.max_diff > 0.05 && run("f_heatdistortion", src.view(), warped, 1.5).sum_diff != now.sum_diff,
              "f_heatdistortion warps and moves over time");
    }

    static void background()
    {
        const core::buffer src = card(64, 48);
        // a half-transparent source so the background shows through
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                float* p = src.view().at(x, y);
                std::for_each(p, p + 4, [](float& c) { c *= 0.5f; });
            }
        }
        const core::buffer bg = solid(src.view().bounds, 1.0f);
        const core::effect& fx = *effects::catalog::find("f_rays");
        core::param_values values(fx.params);
        set(fx, values, "threshold", 10.0); // no rays: output is just source over background
        core::buffer out(src.view().bounds, 4);
        core::render_args args;
        args.src = src.view();
        args.dst = out.view();
        args.background = &bg.view();
        args.params = &values;
        args.geometry = core::frame{32, 24, 64};
        fx.render(args);
        const float* s = src.view().at(10, 10);
        const float* o = out.view().at(10, 10);
        check(std::abs(o[0] - (s[0] + 0.5f)) < 1e-5 && std::abs(o[3] - 1.0f) < 1e-5,
              "f_rays composites the source over the background");
    }

    static void generators()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto mixed = [](const core::effect& fx, core::param_values& v) { set(fx, v, "mix_with_source", 1.0); };

        for (const std::string_view name : {"f_pseudocolor", "f_psykoblobs", "f_psykostripes"})
        {
            check(run(name, src.view(), mixed).max_diff < 1e-5, std::format("{} fully mixed is identity", name));
            check(run(name, src.view(), none).max_diff > 0.05, std::format("{} changes the image by default", name));
        }

        const core::color::rgb red = core::color::hsv_to_rgb(0.0, 1.0, 1.0);
        const core::color::rgb green = core::color::hsv_to_rgb(1.0 / 3.0, 1.0, 1.0);
        const core::color::rgb gray = core::color::hsv_to_rgb(0.7, 0.0, 0.5);
        check(red == core::color::rgb{1, 0, 0} && std::abs(green[1] - 1.0f) < 1e-6 && green[0] < 1e-6 &&
                  gray == core::color::rgb{0.5f, 0.5f, 0.5f},
              "hsv_to_rgb maps hue turns to the primaries");

        check(run("f_psykoblobs", src.view(), none, 0.0).sum_diff !=
                  run("f_psykoblobs", src.view(), none, 0.25).sum_diff,
              "f_psykoblobs colors cycle over time");
        const run_result mono = run("f_psykostripes", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "saturation", 0.0);
        });
        const float* m = mono.out.view().at(12, 30);
        check(std::abs(m[0] - m[1]) < 1e-5 && std::abs(m[1] - m[2]) < 1e-5, "f_psykostripes saturation 0 is gray");

        const core::buffer white = solid(core::rect{0, 0, 192, 108}, 1.0f);
        core::buffer black = solid(core::rect{0, 0, 192, 108}, 0.0f);
        for (int i = 3; i < 192 * 108 * 4; i += 4)
        {
            black.view().data[i] = 1.0f;
        }
        // a 192 px frame at Scale 10 has 1 px font pixels: 5x5 glyphs in 6x6 cells
        const auto ascii = [](double swap) {
            return [swap](const core::effect& fx, core::param_values& v) {
                set(fx, v, "scale", 10.0);
                set(fx, v, "dithering", 0.0);
                set(fx, v, "swap_colors", swap);
            };
        };
        check(run("f_ascii", black.view(), ascii(0.0)).sum_diff == 0.0, "f_ascii draws black as spaces");
        check(run("f_ascii", black.view(), ascii(1.0)).sum_diff == 192.0 * 108.0 * 3.0,
              "f_ascii with swapped colors draws spaces in the font color");
        const run_result hash = run("f_ascii", white.view(), ascii(0.0));
        const double lit = 1.0 + (hash.sum_diff / (192.0 * 108.0 * 3.0));
        check(std::abs(lit - (16.0 / 36.0)) < 0.01, std::format("f_ascii draws white as # ({} lit)", lit));
        check(run("f_ascii", card(64, 48).view(), none).max_diff > 0.5, "f_ascii changes the image by default");

        const auto rolling = [](double factor) {
            return [factor](const core::effect& fx, core::param_values& v) {
                set(fx, v, "rolling_flicker_factor", factor);
            };
        };
        check(run("f_rollingbar", white.view(), rolling(0.0)).max_diff < 1e-6,
              "f_rollingbar with factor 0 is identity");
        // at time 0 the ramp runs from black at the top to the source at the bottom
        const run_result ramp = run("f_rollingbar", white.view(), rolling(1.0), 0.0);
        check(ramp.out.view().at(5, 0)[0] < 0.01f && ramp.out.view().at(5, 107)[0] > 0.99f &&
                  ramp.out.view().at(5, 0)[3] == 1.0f,
              "f_rollingbar ramps from the top of the frame");
        check(run("f_rollingbar", src.view(), none, 0.2).sum_diff !=
                  run("f_rollingbar", src.view(), none, 0.6).sum_diff,
              "f_rollingbar rolls over time");
    }

    static void flares()
    {
        const core::effect& fx = *effects::catalog::find("f_lensflare");
        const auto lenses = core::flare::lenses();
        const auto& lens_param = *std::ranges::find(fx.params, std::string_view("lens"), &core::param::name);
        std::string labels;
        for (const core::flare::lens& l : lenses)
        {
            labels += (labels.empty() ? "" : "|") + std::string(l.name);
        }
        check(lens_param.choices == labels, "f_lensflare Lens popup lists the built-in lenses");

        core::buffer black = solid(core::rect{0, 0, 160, 90}, 0.0f);
        for (int y = 0; y < 90; ++y)
        {
            for (int x = 0; x < 160; ++x)
            {
                black.view().at(x, y)[3] = 1.0f;
            }
        }
        const auto none = [](const core::effect&, core::param_values&) {};
        check(run("f_lensflare", black.view(),
                  [](const core::effect& f, core::param_values& v) {
                      set(f, v, "brightness", 0.0);
                  }).max_diff < 1e-6,
              "f_lensflare with Brightness 0 leaves the clip alone");
        for (std::size_t i = 0; i < lenses.size(); ++i)
        {
            const run_result r = run("f_lensflare", black.view(), [i](const core::effect& f, core::param_values& v) {
                set(f, v, "lens", static_cast<double>(i));
            });
            // the hotspot default sits at (-0.2222, 0) frame units: pixel (44, 45)
            const float* hot = r.out.view().at(44, 45);
            const float* far = r.out.view().at(150, 5);
            check(r.sum_diff > 1.0 && hot[0] + hot[1] + hot[2] > far[0] + far[1] + far[2],
                  std::format("f_lensflare {} draws a flare brightest at the hotspot", lenses[i].name));
        }

        const run_result full = run("f_lensflare", black.view(), none);
        const run_result priority = run("f_lensflare", black.view(), [](const core::effect& f, core::param_values& v) {
            set(f, v, "performance", 1.0);
        });
        check(priority.sum_diff < full.sum_diff, "f_lensflare Priority Only drops elements");

        // an opaque occlusion mask over the whole frame hides the hotspot; inverted it hides nothing
        const core::buffer cover = solid(core::rect{0, 0, 160, 90}, 1.0f);
        const run_result hidden = run("f_lensflare", black.view(), none, 0.5, &cover.view());
        const run_result shown = run(
            "f_lensflare", black.view(),
            [](const core::effect& f, core::param_values& v) { set(f, v, "invert_occlusion", 1.0); }, 0.5,
            &cover.view());
        check(hidden.sum_diff < 1e-3 && std::abs(shown.sum_diff - full.sum_diff) < 1e-3,
              "f_lensflare occlusion hides the flare behind the mask");

        // full softness reaches 20 px around hotspot column 44, so a 1 px occluder at column 46 dims the flare
        const auto soft = [](const core::effect& f, core::param_values& v) { set(f, v, "occlusion_softness", 1.0); };
        const core::buffer clear = solid(core::rect{0, 0, 160, 90}, 0.0f);
        core::buffer wire = solid(core::rect{0, 0, 160, 90}, 0.0f);
        for (int y = 0; y < 90; ++y)
        {
            std::fill_n(wire.view().at(46, y), 4, 1.0f);
        }
        check(run("f_lensflare", black.view(), soft, 0.5, &wire.view()).sum_diff <
                  run("f_lensflare", black.view(), soft, 0.5, &clear.view()).sum_diff,
              "f_lensflare occlusion softness counts a thin occluder near the hotspot");

        const auto flickering = [](const core::effect& f, core::param_values& v) { set(f, v, "flicker_amp", 1.0); };
        check(run("f_lensflare", black.view(), flickering, 0.2).sum_diff !=
                  run("f_lensflare", black.view(), flickering, 1.7).sum_diff,
              "f_lensflare flickers over time");
        const run_result only = run("f_lensflare", black.view(),
                                    [](const core::effect& f, core::param_values& v) { set(f, v, "combine", 2.0); });
        const float* hot = only.out.view().at(44, 45);
        check(hot[3] == std::min(1.0f, std::max({hot[0], hot[1], hot[2]})) && hot[3] > 0.0f &&
                  std::abs(only.sum_diff - full.sum_diff) < 1e-2,
              "f_lensflare Flare Only keeps the flare alone, with alpha from its brightest channel");
        // a bright square on opaque black
        const auto spot = [](int sx, int sy) {
            core::buffer b(core::rect{0, 0, 160, 90}, 4);
            for (int y = 0; y < 90; ++y)
            {
                for (int x = 0; x < 160; ++x)
                {
                    const bool lit = std::abs(x - sx) <= 1 && std::abs(y - sy) <= 1;
                    float* q = b.view().at(x, y);
                    q[0] = q[1] = q[2] = lit ? 2.0f : 0.0f;
                    q[3] = 1.0f;
                }
            }
            return b;
        };
        const core::buffer lit = spot(40, 45);
        const auto red = [](const run_result& r, int x, int y) { return r.out.view().at(x, y)[0]; };
        check(run("f_lensdirt", lit.view(),
                  [](const core::effect& f, core::param_values& v) {
                      set(f, v, "intensity", 0.0);
                      set(f, v, "flare_intensity", 0.0);
                  }).max_diff < 1e-6,
              "f_lensdirt at zero intensity is identity");
        const run_result green = run("f_lensdirt", lit.view(), [](const core::effect& f, core::param_values& v) {
            set(f, v, "intensity", 0.0);
            set(f, v, "haze", 1.0);
            v.set(static_cast<std::size_t>(std::ranges::find(f.params, "flare_color", &core::param::name) -
                                           f.params.begin()),
                  {0.0, 1.0, 0.0});
        });
        check(green.out.view().at(120, 45)[1] > 0.001f && green.out.view().at(120, 45)[0] == 0.0f,
              "f_lensdirt Flare Color tints the flare");
        const run_result ghost = run("f_lensdirt", lit.view(), [](const core::effect& f, core::param_values& v) {
            set(f, v, "intensity", 0.0);
            set(f, v, "haze", 1.0);
            set(f, v, "pivot_angle", 0.0);
        });
        check(red(ghost, 120, 45) > 0.001f && red(ghost, 120, 45) > 4.0f * red(ghost, 20, 45),
              "f_lensdirt flare mirrors the light through the frame centre");
        const run_result dirt = run("f_lensdirt", lit.view(), none);
        check(dirt.sum_diff > 0.0 && dirt.sum_diff == run("f_lensdirt", lit.view(), none).sum_diff,
              "f_lensdirt lights the built-in dirt, the same every time");
        check(run("f_lensdirt", black.view(), none).max_diff < 1e-6, "f_lensdirt without light changes nothing");

        const auto automatic = [](const core::effect& f, core::param_values& v) { set(f, v, "hotspot_mode", 1.0); };
        check(run("f_lensflare", black.view(), automatic).max_diff < 1e-6, "f_lensflare Auto finds no light in black");
        const core::buffer corner = spot(120, 30);
        const run_result found = run("f_lensflare", corner.view(), automatic);
        check(red(found, 120, 30) > red(found, 44, 45) && found.sum_diff > 1.0,
              "f_lensflare Auto puts the flare on the light");
        const auto smooth = [](double amount) {
            return [=](const core::effect& f, core::param_values& v) {
                set(f, v, "hotspot_mode", 1.0);
                set(f, v, "smoothing", amount);
            };
        };
        const run_result smoothed = run("f_lensflare", corner.view(), smooth(5.0));
        check(std::abs(smoothed.sum_diff - found.sum_diff) < 1e-3 * found.sum_diff,
              "f_lensflare even heavy Smoothing keeps a lone light, where it is and as bright");
    }

    static void time_warps()
    {
        const core::effect& fx = *effects::catalog::find("f_timewarprgb");
        const core::buffer src = card(64, 48);
        // opaque 0.2 before, premultiplied 0.7 at half alpha after
        const core::buffer before = solid(src.view().bounds, 0.2f);
        const core::buffer after = solid(src.view().bounds, 0.35f);
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                before.view().at(x, y)[3] = 1.0f;
                after.view().at(x, y)[3] = 0.5f;
            }
        }
        const std::array<offset_frame, 2> frames{{{-1, before.view()}, {1, after.view()}}};
        const auto none = [](const core::effect&, core::param_values&) {};

        core::param_values defaults(fx.params);
        check(fx.frame_offsets(defaults, 0) == std::vector<int>{1, -1}, "f_timewarprgb defaults need frames +1 and -1");
        core::param_values same(fx.params);
        set(fx, same, "red_shift_frames", 2.0);
        set(fx, same, "green_shift_frames", 2.0);
        set(fx, same, "blue_shift_frames", 2.0);
        check(fx.frame_offsets(same, 0) == std::vector<int>{2}, "f_timewarprgb lists each frame once");

        const run_result warped = run("f_timewarprgb", src.view(), none, 0.5, nullptr, frames);
        const float* w = warped.out.view().at(20, 30);
        const float* s = src.view().at(20, 30);
        check(std::abs(w[0] - 0.7f) < 1e-5f && w[1] == s[1] && std::abs(w[2] - 0.2f) < 1e-5f && w[3] == 1.0f,
              "f_timewarprgb takes red from the next frame (straight), green from now and blue from the last");
        check(run("f_timewarprgb", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "red_shift_frames", 0.0);
                      set(fx, v, "blue_shift_frames", 0.0);
                  }).max_diff < 1e-5,
              "f_timewarprgb with no shifts is identity");
        const run_result missing = run("f_timewarprgb", src.view(), none);
        check(missing.out.view().at(20, 30)[0] == 0.0f && missing.out.view().at(20, 30)[2] == 0.0f,
              "f_timewarprgb leaves channels from frames the host has none of black");
        const run_result gray = run(
            "f_timewarprgb", src.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "clamp_chroma", 0.0); }, 0.5, nullptr,
            frames);
        const float* g = gray.out.view().at(20, 30);
        check(std::abs(g[0] - g[1]) < 1e-5f && std::abs(g[1] - g[2]) < 1e-5f, "f_timewarprgb Clamp Chroma 0 is gray");
        const run_result clamped = run(
            "f_timewarprgb", src.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "clamp_chroma", 0.2); }, 0.5, nullptr,
            frames);
        const float* c = clamped.out.view().at(20, 30);
        check(std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}) < 0.2f + 1e-5f,
              "f_timewarprgb Clamp Chroma limits max - min");
        run("f_timewarprgb", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "red_shift_frames", 1.0);
            set(fx, v, "blue_shift_frames", 1.0);
        });
        check(fetched == std::vector<int>{1}, "f_timewarprgb fetches a frame two channels share once");
    }

    // an opaque gray frame
    static core::buffer gray(core::rect r, float value)
    {
        core::buffer b = solid(r, value);
        for (int y = r.y0; y < r.y1; ++y)
        {
            for (int x = r.x0; x < r.x1; ++x)
            {
                b.view().at(x, y)[3] = 1.0f;
            }
        }
        return b;
    }

    static void time_displaces()
    {
        const core::effect& fx = *effects::catalog::find("f_timedisplace");
        const core::rect r{0, 0, 32, 24};
        const core::buffer earlier = gray(r, 0.2f);
        const core::buffer later = gray(r, 0.6f);
        const core::buffer two_back = gray(r, 0.9f);
        const std::array<offset_frame, 3> frames{{{-1, earlier.view()}, {1, later.view()}, {-2, two_back.view()}}};
        // the source is its own matte: black, mid gray (luma 0.5) and white
        const core::buffer black = gray(r, 0.0f);
        const core::buffer mid = gray(r, 0.5f);
        const core::buffer white = gray(r, 1.0f);
        const auto shifts = [](double b, double w, bool interp) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "black_time_shift", b);
                set(fx, v, "white_time_shift", w);
                set(fx, v, "interp_frames", interp ? 1.0 : 0.0);
                set(fx, v, "blur_matte", 0.0);
            };
        };
        const auto at = [](const run_result& res) { return res.out.view().at(10, 10); };

        core::param_values v(fx.params);
        check(fx.frame_offsets(v, 12).size() == 20, "f_timedisplace defaults need frames -10..10");
        shifts(-0.5, 0.5, true)(fx, v);
        check(fx.frame_offsets(v, 12) == std::vector<int>{-1, 1}, "f_timedisplace Interp Frames needs both neighbours");
        shifts(10.0, 10.0, false)(fx, v);
        set(fx, v, "shift_relative_to", 0.0);
        check(fx.frame_offsets(v, 12) == std::vector<int>{-2}, "f_timedisplace Frame 0 counts from frame 0");

        check(at(run("f_timedisplace", black.view(), shifts(-1, 1, false), 0.5, nullptr, frames))[0] == 0.2f,
              "f_timedisplace black matte shows Black Time Shift");
        check(at(run("f_timedisplace", white.view(), shifts(-1, 1, false), 0.5, nullptr, frames))[0] == 0.6f,
              "f_timedisplace white matte shows White Time Shift");
        const run_result now = run("f_timedisplace", mid.view(), shifts(-1, 1, false), 0.5, nullptr, frames);
        check(at(now)[0] == 0.5f && fetched.empty(), "f_timedisplace fetches only the frames some pixel reads");
        const run_result blend = run("f_timedisplace", mid.view(), shifts(-2, 1, true), 0.5, nullptr, frames);
        check(std::abs(at(blend)[0] - 0.35f) < 1e-5f && at(blend)[3] == 1.0f && fetched == std::vector<int>{-1},
              "f_timedisplace Interp Frames blends the two frames around a fractional shift");
        check(at(run("f_timedisplace", mid.view(), shifts(-2, 1, false), 0.5, nullptr, frames))[0] == 0.2f,
              "f_timedisplace without Interp Frames takes the nearest frame");
        // time 0.5 s at 24 fps is frame 12
        const run_result absolute = run(
            "f_timedisplace", black.view(),
            [&](const core::effect& fx, core::param_values& v) {
                shifts(10, 10, false)(fx, v);
                set(fx, v, "shift_relative_to", 0.0);
            },
            0.5, nullptr, frames);
        check(at(absolute)[0] == 0.9f, "f_timedisplace Frame 0 reads absolute frames");
        check(at(run("f_timedisplace", black.view(), shifts(-3, -3, false), 0.5, nullptr, frames))[3] == 0.0f,
              "f_timedisplace frames the host has none of are transparent");
    }

    static void motion_detects()
    {
        const core::effect& fx = *effects::catalog::find("f_motiondetect");
        const core::buffer src = card(64, 48);
        const core::buffer earlier = gray(src.view().bounds, 0.2f);
        const std::array<offset_frame, 1> frames{{{-1, earlier.view()}}};
        const auto none = [](const core::effect&, core::param_values&) {};
        const float* s = src.view().at(20, 30);

        core::param_values v(fx.params);
        check(fx.frame_offsets(v, 0) == std::vector<int>{-1}, "f_motiondetect defaults need the last frame");
        set(fx, v, "delay_frames", 0.0);
        check(fx.frame_offsets(v, 0).empty(), "f_motiondetect Delay Frames 0 needs no other frame");

        const run_result motion = run("f_motiondetect", src.view(), none, 0.5, nullptr, frames);
        const float* m = motion.out.view().at(20, 30);
        check(std::abs(m[0] - std::abs(s[0] - 0.2f)) < 1e-6f && std::abs(m[2] - std::abs(s[2] - 0.2f)) < 1e-6f &&
                  m[3] == 1.0f,
              "f_motiondetect shows the difference from the last frame, opaque");
        const run_result still = run("f_motiondetect", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "delay_frames", 0.0);
        });
        check(still.out.view().at(20, 30)[0] == 0.0f, "f_motiondetect Delay Frames 0 shows no motion");
        const run_result added = run(
            "f_motiondetect", src.view(),
            [](const core::effect& fx, core::param_values& v) {
                set(fx, v, "motion", 1.0);
                set(fx, v, "combine", 2.0);
            },
            0.5, nullptr, frames);
        check(std::abs(added.out.view().at(20, 30)[1] - (2.0f * s[1] - 0.2f)) < 1e-6f,
              "f_motiondetect Brighter added to the clip");
        core::buffer half = card(64, 48);
        std::for_each(half.view().data, half.view().data + 64 * 48 * 4, [](float& c) { c *= 0.5f; });
        const run_result copied = run(
            "f_motiondetect", half.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "output_opacity", 1.0); }, 0.5, nullptr,
            frames);
        const float* h = half.view().at(20, 30);
        const float* o = copied.out.view().at(20, 30);
        check(o[3] == 0.5f && std::abs(o[0] - std::abs(h[0] - 0.2f) * 0.5f) < 1e-6f,
              "f_motiondetect Copy From Input keeps the clip's alpha");
        const run_result missing = run("f_motiondetect", src.view(), none);
        check(missing.out.view().at(20, 30)[0] == s[0], "f_motiondetect differences a missing frame against black");
    }

    static void motion_warps()
    {
        // a soft dot that moved 2 pixels right since the last frame
        const auto dot = [](int cx) {
            core::buffer b = gray(core::rect{0, 0, 64, 48}, 0.0f);
            for (int y = 0; y < 48; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    b.view().at(x, y)[0] = std::exp(-((x - cx) * (x - cx) + (y - 24) * (y - 24)) / 72.0f);
                }
            }
            return b;
        };
        const core::buffer src = dot(26);
        const core::buffer earlier = dot(24);
        const std::array<offset_frame, 1> moved{{{-1, earlier.view()}}};
        const std::array<offset_frame, 1> same{{{-1, src.view()}}};
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto red = [&](const run_result& r, int x) {
            return r.out.view().at(x, 24)[0] - src.view().at(x, 24)[0];
        };

        check(run("f_motionwarp", src.view(), none).max_diff < 1e-5, "f_motionwarp without the last frame is identity");
        check(run("f_motionwarp", src.view(), none, 0.5, nullptr, same).max_diff < 1e-5,
              "f_motionwarp without motion is identity");
        const run_result push = run("f_motionwarp", src.view(), none, 0.5, nullptr, moved);
        check(red(push, 32) > 0.05f && red(push, 20) < -0.05f, "f_motionwarp pushes the dot further along its motion");
        const run_result back = run(
            "f_motionwarp", src.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "direction", 180.0); }, 0.5, nullptr, moved);
        check(red(back, 32) < -0.05f, "f_motionwarp Direction 180 pushes against the motion");
        const run_result smear = run(
            "f_motionwarp", src.view(), [](const core::effect& fx, core::param_values& v) { set(fx, v, "mode", 1.0); },
            0.5, nullptr, moved);
        check(red(smear, 20) > 0.02f && red(smear, 32) < -0.02f, "f_motionwarp Smear trails the dot behind it");
        const run_result slow = run(
            "f_motionwarp", src.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "threshold", 0.1); }, 0.5, nullptr, moved);
        check(slow.max_diff < 1e-5, "f_motionwarp ignores motion under Threshold");
        const core::buffer black = solid(src.view().bounds, 0.0f);
        check(run("f_motionwarp", src.view(), none, 0.5, &black.view(), moved).max_diff < 1e-5,
              "f_motionwarp black matte removes the warp");
        const run_result still = run(
            "f_motionwarp", src.view(),
            [](const core::effect& fx, core::param_values& v) { set(fx, v, "delay_frames", 0.0); }, 0.5, nullptr,
            moved);
        check(still.max_diff < 1e-5 && fetched.empty(), "f_motionwarp Delay Frames 0 reads no frame and is identity");
    }

    // the one frame offset a retime effect reads at `frame`, 0 for the current frame
    static int retime_offset(const core::effect& fx, const core::param_values& v, int frame)
    {
        const std::vector<int> offsets = fx.frame_offsets(v, frame);
        return offsets.empty() ? 0 : offsets[0];
    }

    static void retimes()
    {
        const core::buffer src = card(64, 48);
        const core::buffer other = gray(src.view().bounds, 0.3f);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto at_frame = [](int frame) { return frame / 24.0; };

        const core::effect& freeze = *effects::catalog::find("f_freezeframe");
        core::param_values f(freeze.params);
        check(retime_offset(freeze, f, 12) == -2 && retime_offset(freeze, f, 10) == 0,
              "f_freezeframe holds the first frame of each 5");
        set(freeze, f, "frame_start", 10.0);
        check(retime_offset(freeze, f, 3) == -3 && retime_offset(freeze, f, 5) == 0,
              "f_freezeframe blocks before Frame Start floor");
        const std::array<offset_frame, 1> held{{{-2, other.view()}}};
        check(run("f_freezeframe", src.view(), none, at_frame(12), nullptr, held).out.view().at(20, 30)[0] == 0.3f,
              "f_freezeframe shows the held frame");
        check(run("f_freezeframe", src.view(), none, at_frame(12)).out.view().at(20, 30)[3] == 0.0f,
              "f_freezeframe frames the host has none of are transparent");
        check(run("f_freezeframe", src.view(), none, at_frame(10)).max_diff == 0.0,
              "f_freezeframe shows the clip on the first frame of a block");

        const core::effect& reverse = *effects::catalog::find("f_reverseedits");
        core::param_values r(reverse.params);
        check(retime_offset(reverse, r, 10) == 4 && retime_offset(reverse, r, 12) == 0 &&
                  retime_offset(reverse, r, 14) == -4,
              "f_reverseedits plays each 5 frames backwards");
        set(reverse, r, "edits_start", 2.0);
        check(retime_offset(reverse, r, 1) == -4, "f_reverseedits blocks count from Edits Start");
        const std::array<offset_frame, 1> ahead{{{4, other.view()}}};
        check(run("f_reverseedits", src.view(), none, at_frame(10), nullptr, ahead).out.view().at(20, 30)[0] == 0.3f,
              "f_reverseedits shows the block's last frame first");

        const core::effect& jitter = *effects::catalog::find("f_jitterframes");
        core::param_values j(jitter.params);
        std::set<int> jumps;
        for (int frame = 0; frame < 200; ++frame)
        {
            jumps.insert(retime_offset(jitter, j, frame));
        }
        check(*jumps.begin() >= 0 && *jumps.rbegin() <= 10 && jumps.size() > 5,
              "f_jitterframes jumps 0 .. Jitter Frame Dist frames ahead");
        set(jitter, j, "edit_frame_length", 4.0);
        check(retime_offset(jitter, j, 8) == retime_offset(jitter, j, 11),
              "f_jitterframes keeps one jump through an edit");
        const int jump = retime_offset(jitter, core::param_values(jitter.params), 12);
        const std::array<offset_frame, 1> jumped{{{jump, other.view()}}};
        check(jump == 0 ||
                  run("f_jitterframes", src.view(), none, at_frame(12), nullptr, jumped).out.view().at(20, 30)[0] ==
                      0.3f,
              "f_jitterframes shows the frame it jumped to");
    }
    static void slit_scans()
    {
        const core::effect& fx = *effects::catalog::find("f_slitscan");
        const core::rect r{0, 0, 32, 24};
        const core::buffer now = gray(r, 0.5f);
        const core::buffer earlier = gray(r, 0.2f);
        const core::buffer two_back = gray(r, 0.9f);
        const std::array<offset_frame, 2> frames{{{-1, earlier.view()}, {-2, two_back.view()}}};
        const auto scan = [](double span, double angle) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "time_span", span);
                set(fx, v, "angle", angle);
                set(fx, v, "interp_frames", 0.0);
            };
        };

        core::param_values v(fx.params);
        check(fx.frame_offsets(v, 12).size() == 30, "f_slitscan defaults need the last 30 frames");
        scan(2.0, 0.0)(fx, v);
        check(fx.frame_offsets(v, 12) == std::vector<int>{-2, -1}, "f_slitscan reads back to Time Span");

        const run_result down = run("f_slitscan", now.view(), scan(2.0, 0.0), 0.5, nullptr, frames);
        check(down.out.view().at(5, 0)[0] == 0.5f && down.out.view().at(5, 12)[0] == 0.2f &&
                  down.out.view().at(5, 23)[0] == 0.9f,
              "f_slitscan delays each row more from top to bottom");
        const run_result left = run("f_slitscan", now.view(), scan(2.0, 90.0), 0.5, nullptr, frames);
        check(left.out.view().at(0, 5)[0] == 0.9f && left.out.view().at(31, 5)[0] == 0.5f,
              "f_slitscan Angle 90 delays from right to left");
        check(run("f_slitscan", now.view(), scan(0.0, 0.0), 0.5, nullptr, frames).max_diff == 0.0 && fetched.empty(),
              "f_slitscan Time Span 0 is identity and reads no frame");
    }

    // a soft red dot at (cx, 24) on black
    static core::buffer dot(int cx)
    {
        core::buffer b = gray(core::rect{0, 0, 64, 48}, 0.0f);
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                b.view().at(x, y)[0] = std::exp(-((x - cx) * (x - cx) + (y - 24) * (y - 24)) / 72.0f);
            }
        }
        return b;
    }

    static void datamoshes()
    {
        const core::effect& fx = *effects::catalog::find("f_datamosh");
        const core::buffer src = dot(26);
        const core::buffer key = dot(24);
        const core::buffer still = gray(src.view().bounds, 0.3f);
        const std::array<offset_frame, 1> moved{{{-1, key.view()}}};
        const std::array<offset_frame, 1> flat{{{-1, still.view()}}};
        // with Keyframe Every 4, frame 12 is a keyframe and frame 13 is one past it
        const auto every4 = [](double amount) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "keyframe_every", 4.0);
                set(fx, v, "amount", amount);
                set(fx, v, "block_size", 0.0);
            };
        };
        const double keyframe = 12.0 / 24.0;
        const double after = 13.0 / 24.0;

        core::param_values v(fx.params);
        every4(1.0)(fx, v);
        check(fx.frame_offsets(v, 15) == std::vector<int>{-3, -2, -1} && fx.frame_offsets(v, 12).empty(),
              "f_datamosh reads every frame since the keyframe");
        check(run("f_datamosh", src.view(), every4(1.0), keyframe, nullptr, moved).max_diff == 0.0 && fetched.empty(),
              "f_datamosh shows the clip on a keyframe");
        const run_result held = run("f_datamosh", src.view(), every4(1.0), after, nullptr, flat);
        check(std::abs(held.out.view().at(26, 24)[0] - 0.3f) < 1e-5f,
              "f_datamosh keeps the pixels of the keyframe instead of the new frame");
        const run_result dragged = run("f_datamosh", src.view(), every4(1.0), after, nullptr, moved);
        const auto red = [&](const run_result& res, int x) {
            return res.out.view().at(x, 24)[0] - key.view().at(x, 24)[0];
        };
        check(red(dragged, 28) > 0.05f && red(dragged, 20) < -0.05f,
              "f_datamosh drags the keyframe along the motion of the clip");
        const run_result frozen = run("f_datamosh", src.view(), every4(0.0), after, nullptr, moved);
        check(std::abs(red(frozen, 28)) < 1e-6f && std::abs(red(frozen, 20)) < 1e-6f,
              "f_datamosh Amount 0 holds the keyframe");
        check(run("f_datamosh", src.view(), every4(1.0), after).out.view().at(26, 24)[3] == 0.0f,
              "f_datamosh is transparent when the host has no keyframe");
    }

    static void screens()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};

        check(run("f_crt", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      for (const std::string_view name : {"mask_strength", "scanlines", "curvature", "glow"})
                      {
                          set(fx, v, name, 0.0);
                      }
                      set(fx, v, "brightness", 1.0);
                  }).max_diff < 1e-6,
              "f_crt without mask, scan lines, curvature or glow is identity");
        check(run("f_crt", src.view(), none).max_diff > 0.05, "f_crt changes the image by default");
        const run_result bent = run("f_crt", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "curvature", 0.5);
            set(fx, v, "glow", 0.0);
        });
        check(bent.out.view().at(0, 0)[3] == 0.0f && bent.out.view().at(32, 24)[3] == 1.0f,
              "f_crt Curvature leaves the corners past the glass dark");

        const core::buffer quarter = gray(src.view().bounds, 0.25f);
        const auto dithered = [](double method, double amount, double pixel_size) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "method", method);
                set(fx, v, "amount", amount);
                set(fx, v, "pixel_size", pixel_size);
            };
        };
        check(run("f_dither", quarter.view(), dithered(0.0, 0.0, 0.0)).out.view().at(10, 10)[0] == 0.0f,
              "f_dither Amount 0 rounds to the nearest level");
        for (const double method : {0.0, 1.0})
        {
            const run_result res = run("f_dither", quarter.view(), dithered(method, 1.0, 0.0));
            const auto values = std::span(res.out.view().data, static_cast<std::size_t>(64 * 48 * 4));
            const bool two_levels = std::ranges::all_of(values, [](float c) { return c == 0.0f || c == 1.0f; });
            const double mean = 0.25 + (res.sum_diff / (64.0 * 48.0 * 3.0));
            check(two_levels && std::abs(mean - 0.25) < 0.03,
                  std::format("f_dither method {} keeps the mean with two levels ({})", method, mean));
        }
        // every output is exactly one of the levels n / (Levels - 1); 50 levels has 49 * (1 / 49) != 1 in float, so
        // a reciprocal shortcut shows up there too
        for (const double method : {0.0, 1.0})
        {
            for (const int levels : {2, 3, 50})
            {
                const run_result res = run("f_dither", src.view(), [&](const core::effect& fx, core::param_values& v) {
                    set(fx, v, "method", method);
                    set(fx, v, "levels", levels);
                    set(fx, v, "pixel_size", 0.0);
                });
                std::set<float> exact;
                for (int n = 0; n < levels; ++n)
                {
                    exact.insert(static_cast<float>(static_cast<double>(n) / (levels - 1)));
                }
                const auto out = res.out.view();
                bool on_levels = true;
                for (int y = out.bounds.y0; y < out.bounds.y1; ++y)
                {
                    for (int x = out.bounds.x0; x < out.bounds.x1; ++x)
                    {
                        const float* d = out.at(x, y);
                        on_levels = on_levels &&
                                    (d[3] != 1.0f || std::all_of(d, d + 3, [&](float c) { return exact.contains(c); }));
                    }
                }
                check(on_levels,
                      std::format("f_dither method {} with {} levels outputs exactly those levels", method, levels));
            }
        }
        const run_result cells = run("f_dither", quarter.view(), dithered(0.0, 1.0, 4.0 / 64.0));
        check(std::ranges::all_of(std::array{1, 2, 3},
                                  [&](int i) { return cells.out.view().at(i, i)[0] == cells.out.view().at(0, 0)[0]; }),
              "f_dither Pixel Size dithers whole cells");
        const run_result mono = run("f_dither", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "monochrome", 1.0);
        });
        const float* m = mono.out.view().at(12, 30);
        check(m[0] == m[1] && m[1] == m[2], "f_dither Monochrome is gray");
        check(run("f_dither", src.view(), none).max_diff > 0.05, "f_dither changes the image by default");
    }

    static void flow_vectors()
    {
        const auto none = [](const core::effect&, core::param_values&) {};
        const core::buffer src = dot(26);
        const core::buffer key = dot(24);
        const std::array<offset_frame, 1> moved{{{-1, key.view()}}};

        check(run("f_flowvectors", src.view(), none).max_diff == 0.0,
              "f_flowvectors without an earlier frame is identity");
        const auto only = [](double opacity) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "output", 1.0);
                set(fx, v, "opacity", opacity);
                set(fx, v, "line_width", 2.0 / 64.0);
            };
        };
        const run_result drawn = run("f_flowvectors", src.view(), only(1.0), 0.5, nullptr, moved);
        const auto alphas = std::views::iota(0, 64 * 48) |
                            std::views::transform([&](int i) { return drawn.out.view().data[(i * 4) + 3]; });
        check(std::ranges::max(alphas) > 0.5f && drawn.out.view().at(2, 2)[3] == 0.0f,
              "f_flowvectors draws lines only where the clip moves");
        check(std::ranges::all_of(
                  std::span(run("f_flowvectors", src.view(), only(0.0), 0.5, nullptr, moved).out.view().data,
                            static_cast<std::size_t>(64 * 48 * 4)),
                  [](float c) { return c == 0.0f; }),
              "f_flowvectors Vectors Only at Opacity 0 is empty");
        const run_result down = run(
            "f_flowvectors", src.view(),
            [&](const core::effect& fx, core::param_values& v) {
                only(1.0)(fx, v);
                set(fx, v, "rotate", 90.0);
                set(fx, v, "length", 10.0);
            },
            0.5, nullptr, moved);
        const auto below = std::views::iota(36, 44) | std::views::transform([&](int y) {
                               return std::ranges::max(std::views::iota(20, 32) | std::views::transform([&](int x) {
                                                           return down.out.view().at(x, y)[3];
                                                       }));
                           });
        check(std::ranges::max(below) > 0.5f, "f_flowvectors Rotate turns the lines, drawn across row bands");
        const auto scattered = [&](const core::effect& fx, core::param_values& v) {
            only(1.0)(fx, v);
            set(fx, v, "randomness", 1.0);
            set(fx, v, "style", 2.0);
            set(fx, v, "length_mode", 1.0);
        };
        const double dots = run("f_flowvectors", src.view(), scattered, 0.5, nullptr, moved).sum_diff;
        check(dots != run("f_flowvectors", src.view(), only(1.0), 0.5, nullptr, moved).sum_diff &&
                  dots == run("f_flowvectors", src.view(), scattered, 0.5, nullptr, moved).sum_diff,
              "f_flowvectors scattered dots are repeatable");
        const auto alpha_sum = [](const run_result& r, int y0, int y1) {
            double sum = 0.0;
            for (int y = y0; y < y1; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    sum += r.out.view().at(x, y)[3];
                }
            }
            return sum;
        };
        const auto drawn_with = [&](std::string_view name, double value) {
            return run(
                "f_flowvectors", src.view(),
                [&](const core::effect& fx, core::param_values& v) {
                    only(1.0)(fx, v);
                    set(fx, v, "style", 0.0);
                    set(fx, v, "rotate", 90.0);
                    set(fx, v, "length", 10.0);
                    set(fx, v, name, value);
                },
                0.5, nullptr, moved);
        };
        check(alpha_sum(drawn_with("line_width", 0.0), 0, 48) == 0.0, "f_flowvectors Line Width 0 draws nothing");
        check(alpha_sum(drawn_with("taper", 1.0), 0, 48) < alpha_sum(drawn_with("taper", 0.0), 0, 48),
              "f_flowvectors Taper thins the lines");
        check(alpha_sum(drawn_with("centered", 1.0), 0, 12) > alpha_sum(drawn_with("centered", 0.0), 0, 12) + 1.0,
              "f_flowvectors Centered reaches back past the grid points");
        const auto fixed = [&](double length) {
            return run(
                "f_flowvectors", src.view(),
                [&](const core::effect& fx, core::param_values& v) {
                    only(1.0)(fx, v);
                    set(fx, v, "style", 0.0);
                    set(fx, v, "length_mode", 1.0);
                    set(fx, v, "fixed_length", length);
                },
                0.5, nullptr, moved);
        };
        check(alpha_sum(fixed(8.0 / 64.0), 0, 48) > alpha_sum(fixed(2.0 / 64.0), 0, 48) + 1.0,
              "f_flowvectors Fixed Length sets how long the lines are");
        const run_result added = run(
            "f_flowvectors", src.view(),
            [&](const core::effect& fx, core::param_values& v) {
                only(1.0)(fx, v);
                set(fx, v, "output", 2.0);
            },
            0.5, nullptr, moved);
        check(added.sum_diff > 1.0 && std::ranges::all_of(std::views::iota(0, 64 * 48 * 4),
                                                          [&](int i) {
                                                              return i % 4 == 3 ||
                                                                     added.out.view().data[i] >= src.view().data[i];
                                                          }),
              "f_flowvectors Add only brightens the clip");
        const run_result heat = run(
            "f_flowvectors", src.view(),
            [&](const core::effect& fx, core::param_values& v) {
                only(1.0)(fx, v);
                set(fx, v, "style", 3.0);
                set(fx, v, "color_mode", 4.0);
            },
            0.5, nullptr, moved);
        check(std::ranges::all_of(std::span(heat.out.view().at(26, 24), 4), [](float c) { return c == 1.0f; }) &&
                  heat.out.view().at(2, 2)[3] == 0.0f,
              "f_flowvectors Heatmap glows white where the clip moves fastest and leaves still parts clear");
    }

    static void melts()
    {
        const core::effect& fx = *effects::catalog::find("f_melt");
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        // straight drips Amount 2 / 64 long, so every pixel comes from 2 above
        const auto straight = [](double mode, double direction, double luma_weight = 0.0) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "mode", mode);
                set(fx, v, "direction", direction);
                set(fx, v, "amount", 2.0 / 64.0);
                set(fx, v, "variation", 0.0);
                set(fx, v, "luma_weight", luma_weight);
            };
        };
        check(fx.frame_offsets == nullptr, "f_melt reads only the current frame");
        for (const double mode : {0.0, 1.0, 2.0})
        {
            check(run("f_melt", src.view(),
                      [=](const core::effect& fx, core::param_values& v) {
                          set(fx, v, "mode", mode);
                          set(fx, v, "amount", 0.0);
                      }).max_diff == 0.0,
                  std::format("f_melt mode {} at Amount 0 is identity", mode));
        }
        const run_result shifted = run("f_melt", src.view(), straight(0.0, 0.0));
        const auto row_from = [&](const run_result& r, int dx, int dy) {
            return std::ranges::all_of(std::views::iota(0, 64), [&](int x) {
                return std::ranges::all_of(std::views::iota(0, 48), [&](int y) {
                    const int sx = std::clamp(x + dx, 0, 63);
                    const int sy = std::clamp(y + dy, 0, 47);
                    return std::ranges::equal(std::span(r.out.view().at(x, y), 4), std::span(src.view().at(sx, sy), 4));
                });
            });
        };
        check(row_from(shifted, 0, -2), "f_melt Shift pulls each pixel from Amount above, stretching the top edge");
        check(row_from(run("f_melt", src.view(), straight(0.0, 90.0)), 2, 0), "f_melt Direction 90 runs right to left");
        const auto luma = [](const float* c) { return core::color::luma(c[0], c[1], c[2]); };
        const auto compare = [&](double mode, auto&& keeps) {
            const run_result r = run("f_melt", src.view(),
                                     [=](const core::effect& fx, core::param_values& v) { set(fx, v, "mode", mode); });
            return std::ranges::all_of(std::views::iota(0, 64 * 48), [&](int i) {
                return keeps(luma(r.out.view().data + (i * 4)), luma(src.view().data + (i * 4)));
            });
        };
        check(compare(1.0, std::greater_equal<>{}), "f_melt Brightest never darkens a pixel");
        check(compare(2.0, std::less_equal<>{}), "f_melt Darkest never brightens a pixel");
        check(run("f_melt", src.view(), none, 0.5).sum_diff != run("f_melt", src.view(), none, 0.9).sum_diff,
              "f_melt drips flow over time");
        const auto wobbled = [&](double amount, double wobble) {
            return run("f_melt", src.view(), [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "mode", 0.0);
                set(fx, v, "amount", amount);
                set(fx, v, "wobble", wobble);
            });
        };
        check(wobbled(0.0, 0.05).max_diff == 0.0, "f_melt Wobble leaves the clip alone at Amount 0");
        check(wobbled(0.1, 0.05).sum_diff != wobbled(0.1, 0.0).sum_diff, "f_melt Wobble sways the drips");
        check(wobbled(1e-44, 0.05).max_diff == 0.0, "f_melt Wobble leaves the clip alone at a vanishing Amount");
        // NaN and infinities built from their bits, so fast-math builds keep them; no mode may read out of bounds
        for (const std::uint32_t bits : {0x7fc00000U, 0x7f800000U, 0xff800000U})
        {
            core::buffer wild = card(64, 48);
            wild.view().at(40, 20)[1] = std::bit_cast<float>(bits);
            for (const double mode : {0.0, 1.0, 2.0})
            {
                const run_result r = run("f_melt", wild.view(), straight(mode, 0.0, 0.5));
                check(core::finite(r.out.view().at(10, 40)[1]),
                      std::format("f_melt mode {} renders a source holding NaN or infinity", mode));
            }
        }
        // white over black at row 24: Luma Weight 1 holds the black still, -1 makes it run twice as far
        core::buffer split = gray(src.view().bounds, 0.0f);
        for (int y = 0; y < 24; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                std::fill_n(split.view().at(x, y), 4, 1.0f);
            }
        }
        check(run("f_melt", split.view(), straight(0.0, 0.0, 1.0)).out.view().at(10, 24)[0] == 0.0f &&
                  run("f_melt", split.view(), straight(0.0, 0.0, -1.0)).out.view().at(10, 25)[0] == 1.0f,
              "f_melt Luma Weight runs bright or dark pixels further");
    }

    static void bit_shifts()
    {
        const core::buffer src = card(64, 48);
        const core::buffer quarter = gray(src.view().bounds, 0.25f);
        const auto bits = [](double depth, double rotate, double xor_bits) {
            return [=](const core::effect& fx, core::param_values& v) {
                set(fx, v, "bits", depth);
                set(fx, v, "rotate", rotate);
                set(fx, v, "xor_bits", xor_bits);
            };
        };
        check(run("f_bitshift", src.view(), bits(8.0, 0.0, 0.0)).max_diff < 0.5 / 255.0 + 1e-6,
              "f_bitshift without rotate or xor only rounds to Bits");
        check(run("f_bitshift", src.view(), bits(16.0, 16.0, 0.0)).max_diff < 1e-5,
              "f_bitshift rotating by all Bits changes nothing");
        check(std::abs(run("f_bitshift", quarter.view(), bits(8.0, 0.0, 255.0)).out.view().at(5, 5)[0] -
                       191.0f / 255.0f) < 1e-6f,
              "f_bitshift Xor with every bit set inverts the value");
        check(std::abs(run("f_bitshift", quarter.view(), bits(8.0, 1.0, 0.0)).out.view().at(5, 5)[0] -
                       128.0f / 255.0f) < 1e-6f,
              "f_bitshift Rotate 1 doubles a value below half");
        check(run("f_bitshift", src.view(), [](const core::effect&, core::param_values&) {}).max_diff > 0.1,
              "f_bitshift changes the image by default");
        const auto pixel = [&](const core::buffer& img, auto&& setup) {
            const run_result r = run("f_bitshift", img.view(), setup);
            const float* d = r.out.view().at(5, 5);
            return std::array<float, 3>{d[0], d[1], d[2]};
        };
        check(pixel(quarter,
                    [&](const core::effect& fx, core::param_values& v) {
                        bits(8.0, 0.0, 0.0)(fx, v);
                        set(fx, v, "bit_mask", 0.0);
                    }) == std::array<float, 3>{},
              "f_bitshift Bit Mask 0 clears every bit");
        // 64 rotated by 0, 1 and 2 within 8 bits: 64, 128 and 256 wrapping to 1
        const std::array<float, 3> spread = pixel(quarter, [&](const core::effect& fx, core::param_values& v) {
            bits(8.0, 0.0, 0.0)(fx, v);
            set(fx, v, "channel_spread", 1.0);
        });
        constexpr std::array<float, 3> ROTATED{64.0f / 255.0f, 128.0f / 255.0f, 1.0f / 255.0f};
        check(std::ranges::all_of(std::views::iota(0, 3),
                                  [&](int c) { return std::abs(spread[c] - ROTATED[c]) < 1e-6f; }),
              "f_bitshift Channel Spread rotates each channel one more bit");
        const core::buffer bright = gray(src.view().bounds, 2.0f);
        check(run("f_bitshift", bright.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "amount", 0.0);
                  }).max_diff == 0.0,
              "f_bitshift Amount 0 passes values above 1 through");
    }

    static void fogs()
    {
        const core::buffer src = card(64, 48);
        // depth runs from near at the left to far at the right
        core::buffer ramp(src.view().bounds, 4);
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 64; ++x)
            {
                float* d = ramp.view().at(x, y);
                std::fill_n(d, 3, static_cast<float>(x) / 63.0f);
                d[3] = 1.0f;
            }
        }
        const core::effect& fx = *effects::catalog::find("f_fog");
        const auto fogged = [&](auto&& setup) {
            core::param_values values(fx.params);
            set(fx, values, "z_buffer_type", 0.0);
            set(fx, values, "turbulence", 0.0);
            setup(values);
            core::buffer out(src.view().bounds, 4);
            core::render_args args;
            args.src = src.view();
            args.dst = out.view();
            args.background = &ramp.view();
            args.params = &values;
            args.geometry = core::frame{32, 24, 64};
            args.time = 0.5;
            fx.render(args);
            return out;
        };
        const core::buffer linear = fogged([&](core::param_values& v) {
            set(fx, v, "falloff", 0.0);
            set(fx, v, "density", 1.0);
            set(fx, v, "fog_color", 1.0);
        });
        const auto expect = [&](int x, float t) {
            const float* s = src.view().at(x, 10);
            const float* o = linear.view().at(x, 10);
            return std::ranges::all_of(std::views::iota(0, 3),
                                       [&](int c) { return std::abs(o[c] - (s[c] + ((1.0f - s[c]) * t))) < 1e-5f; });
        };
        check(expect(0, 0.0f) && expect(21, 21.0f / 63.0f) && expect(63, 1.0f),
              "f_fog Linear fades to the fog color from Fog Start to Fog End");
        const core::buffer matte = fogged([&](core::param_values& v) { set(fx, v, "show", 2.0); });
        check(std::ranges::all_of(std::views::iota(1, 64),
                                  [&](int x) { return matte.view().at(x, 10)[0] > matte.view().at(x - 1, 10)[0]; }),
              "f_fog Exponential thickens with depth");
        const core::buffer clear = fogged([&](core::param_values& v) { set(fx, v, "opacity", 0.0); });
        check(std::equal(clear.view().data, clear.view().data + (64 * 48 * 4), src.view().data),
              "f_fog Opacity 0 leaves the clip alone");
        const core::buffer depth = fogged([&](core::param_values& v) { set(fx, v, "show", 1.0); });
        check(std::abs(depth.view().at(21, 10)[0] - (21.0f / 63.0f)) < 1e-6f && depth.view().at(21, 10)[3] == 1.0f,
              "f_fog Show Depth shows the depth map");

        // no depth map reads as far everywhere, so only the noise changes the fog
        const auto wispy = [](double turbulence, double time) {
            return run(
                "f_fog", card(64, 48).view(),
                [=](const core::effect& f, core::param_values& v) {
                    set(f, v, "turbulence", turbulence);
                    set(f, v, "density", 1.0);
                },
                time);
        };
        check(wispy(0.0, 0.5).sum_diff != wispy(1.0, 0.5).sum_diff, "f_fog Turbulence breaks up the fog");
        check(wispy(1.0, 0.5).sum_diff != wispy(1.0, 1.5).sum_diff, "f_fog drifts over time");

        const auto none = [](const core::effect&, core::param_values&) {};
        const double defaults = run("f_fog", src.view(), none).sum_diff;
        check(std::abs(defaults) > 1.0, "f_fog changes the clip at the defaults");
        check(defaults == run("f_fog", src.view(), none).sum_diff, "f_fog is repeatable");

        // the noise worked out for whole rows and batches is the one sampled a point at a time, whatever the direction
        // and density of the samples
        constexpr int SAMPLES = 300;
        double noise_error = 0.0;
        core::noise::row_noise rows;
        for (const double step : {0.013, -0.21, 0.0, 7.3})
        {
            for (const double z : {0.25, -1.25, 5.5})
            {
                std::vector<double> xs(SAMPLES);
                std::vector<double> ys(SAMPLES);
                std::vector<double> zs(SAMPLES, z);
                std::vector<float> row_2d(SAMPLES);
                std::vector<float> row_3d(SAMPLES);
                std::vector<float> many(SAMPLES);
                std::vector<float> many_z(SAMPLES);
                for (int i = 0; i < SAMPLES; ++i)
                {
                    xs[static_cast<std::size_t>(i)] = -1.7 + (step * i);
                    ys[static_cast<std::size_t>(i)] = 0.7 - (0.31 * i);
                }
                rows.fbm_2d(9, -1.7, step, z, 4, row_2d.data(), SAMPLES);
                rows.fbm_3d(0, -1.7, step, 0.7, z, 4, 0.6, row_3d.data(), SAMPLES);
                core::noise::fbm_3d_many(0, xs.data(), ys.data(), nullptr, z, 4, 0.5, many.data(), SAMPLES);
                core::noise::fbm_3d_many(0, xs.data(), ys.data(), zs.data(), 0.0, 4, 0.5, many_z.data(), SAMPLES);
                for (std::size_t i = 0; i < SAMPLES; ++i)
                {
                    const double want = core::noise::fbm_3d(0, xs[i], ys[i], z, 4, 0.5);
                    noise_error = std::max({noise_error, std::abs(row_2d[i] - core::noise::fbm_2d(9, xs[i], z, 4)),
                                            std::abs(row_3d[i] - core::noise::fbm_3d(0, xs[i], 0.7, z, 4, 0.6)),
                                            std::abs(many[i] - want), std::abs(many_z[i] - want)});
                }
            }
        }
        check(noise_error < 2e-6, "row and batch noise match the pointwise one");
    }

    static void shake_depths()
    {
        // near red on the left, far blue with green stripes on the right, split at x = 32
        constexpr int W = 64;
        constexpr int H = 48;
        core::buffer src(core::rect{0, 0, W, H}, 4);
        core::buffer depth(core::rect{0, 0, W, H}, 4);
        for (int y = 0; y < H; ++y)
        {
            for (int x = 0; x < W; ++x)
            {
                const bool near = x < 32;
                float* s = src.view().at(x, y);
                s[0] = near ? 1.0f : 0.0f;
                s[1] = !near && (x / 4) % 2 == 0 ? 0.5f : 0.0f;
                s[2] = near ? 0.0f : 1.0f;
                s[3] = 1.0f;
                float* d = depth.view().at(x, y);
                std::fill_n(d, 3, near ? 0.0f : 1.0f);
                d[3] = 1.0f;
            }
        }
        const core::effect& fx = *effects::catalog::find("f_shake");
        // a pure sideways wave: the near surface reads its source about 4.4 px to the right
        const auto shaken = [&](const core::image* z, auto&& setup) {
            core::param_values values(fx.params);
            set(fx, values, "x_rand_amp", 0.0);
            set(fx, values, "y_rand_amp", 0.0);
            set(fx, values, "x_wave_amp", 0.1);
            set(fx, values, "z_buffer_type", 0.0);
            setup(values);
            core::buffer out(src.view().bounds, 4);
            core::render_args args;
            args.src = src.view();
            args.dst = out.view();
            args.background = z;
            args.params = &values;
            args.geometry = centered_frame(W, H);
            args.time = 0.53;
            fx.render(args);
            return out;
        };
        const auto same = [](const core::buffer& a, const core::buffer& b, int x0, int x1) {
            for (int y = 0; y < H; ++y)
            {
                for (int x = x0; x < x1; ++x)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        if (std::abs(a.view().at(x, y)[c] - b.view().at(x, y)[c]) > 1e-5f)
                        {
                            return false;
                        }
                    }
                }
            }
            return true;
        };
        const auto keep = [](core::param_values&) {};
        const core::buffer flat = shaken(nullptr, keep);
        check(!same(flat, src, 0, W), "f_shake depth test setup moves the image");
        check(same(shaken(&depth.view(), [&](core::param_values& v) { set(fx, v, "parallax", 0.0); }), flat, 0, W),
              "f_shake Parallax 0 ignores the depth map");
        const core::buffer parallax = shaken(&depth.view(), keep);
        check(same(parallax, src, 33, W), "f_shake Parallax 1 holds the far surface still");
        check(same(parallax, flat, 0, 24), "f_shake moves the near surface by the full shake");
        // the near surface slides left, uncovering a gap that is filled from the far surface, not smeared red/blue
        const auto pure = [&](int x, int y, int c) {
            const float* o = parallax.view().at(x, y);
            return std::abs(o[c] - 1.0f) < 1e-3f && std::abs(o[2 - c]) < 1e-3f;
        };
        check(std::ranges::all_of(
                  std::views::iota(0, H),
                  [&](int y) {
                      return std::ranges::all_of(std::views::iota(29, 33), [&](int x) { return pure(x, y, 2); }) &&
                             std::ranges::all_of(std::views::iota(0, 27), [&](int x) { return pure(x, y, 0); });
                  }),
              "f_shake fills the parallax gap by stretching the far surface");
        const core::buffer swing = shaken(&depth.view(), [&](core::param_values& v) { set(fx, v, "parallax", 2.0); });
        check(std::abs(swing.view().at(34, 10)[2] - 1.0f) < 1e-3f && !same(swing, src, 40, W - 8),
              "f_shake Parallax 2 moves the far surface against the near one");
        const core::buffer shown = shaken(&depth.view(), [&](core::param_values& v) { set(fx, v, "show", 1.0); });
        check(shown.view().at(10, 10)[0] == 0.0f && shown.view().at(50, 10)[0] == 1.0f &&
                  shown.view().at(50, 10)[3] == 1.0f,
              "f_shake Show Depth shows the depth map");
        const core::buffer ranged = shaken(&depth.view(), [&](core::param_values& v) {
            set(fx, v, "show", 1.0);
            set(fx, v, "near_depth", 1.0);
            set(fx, v, "far_depth", 0.0);
        });
        check(ranged.view().at(10, 10)[0] == 1.0f && ranged.view().at(50, 10)[0] == 0.0f,
              "f_shake Show Depth shows the depth after Near Depth and Far Depth, which may run backwards");
        // everything far: nothing moves, even where the near surface would read past the frame edge
        core::buffer far(depth.view().bounds, 4);
        std::fill_n(far.view().data, W * H * 4, 1.0f);
        check(same(shaken(&far.view(), [&](core::param_values& v) { set(fx, v, "wrap", 0.0); }), src, 0, W),
              "f_shake reads depth past the frame edge as the edge's depth");
        const core::buffer busy = shaken(&depth.view(), [&](core::param_values& v) {
            set(fx, v, "red_phase", 0.05);
            set(fx, v, "motion_blur", 1.0);
            set(fx, v, "z_wave_amp", 0.2);
            set(fx, v, "tilt_wave_amp", 10.0);
        });
        check(std::all_of(busy.view().data, busy.view().data + (W * H * 4), [](float c) { return core::finite(c); }) &&
                  !same(busy, parallax, 0, W),
              "f_shake depth with per-channel paths, motion blur, zoom and tilt renders");
    }

    // NaN and infinities built from their bits, so fast-math builds of the test can't fold them away either
    static void non_finite_shifts()
    {
        const double nan = std::bit_cast<double>(0x7ff8000000000000ULL);
        const double inf = std::bit_cast<double>(0x7ff0000000000000ULL);
        const float nan_f = std::bit_cast<float>(0x7fc00000U);
        const float inf_f = std::bit_cast<float>(0x7f800000U);
        check(core::finite(0.0) && core::finite(-1e300) && core::finite(std::numeric_limits<double>::max()) &&
                  !core::finite(nan) && !core::finite(inf) && !core::finite(-inf),
              "core::finite tells finite doubles from NaN and infinities");
        check(core::finite(1.5f) && core::finite(std::numeric_limits<float>::lowest()) && !core::finite(nan_f) &&
                  !core::finite(inf_f) && !core::finite(-inf_f),
              "core::finite tells finite floats from NaN and infinities");

        // pixels 0-2 ask for NaN, +inf and -inf frames from now and fall back to span.lo; pixel 3 stays on now
        constexpr int W = 4;
        const core::buffer src = solid(core::rect{0, 0, W, 1}, 0.5f);
        const core::buffer past = solid(core::rect{0, 0, W, 1}, 0.25f);
        core::buffer out(src.view().bounds, 4);
        core::render_args args;
        args.src = src.view();
        args.dst = out.view();
        args.frame_at = [&](int offset) { return offset == -2 ? core::buffer::copy_of(past.view()) : core::buffer{}; };
        const std::array<float, W> asked{nan_f, inf_f, -inf_f, 0.4f};
        core::retime::render_shifts(args, core::retime::span{.lo = -2, .hi = 1},
                                    [&](int, float* shifts) { std::ranges::copy(asked, shifts); });
        const auto red = [&](int x) { return out.view().at(x, 0)[0]; };
        check(red(0) == 0.25f && red(1) == 0.25f && red(2) == 0.25f && red(3) == 0.5f,
              "retime shifts that are NaN or infinite read span.lo, also in fast-math builds");
    }

    static void vhs_tapes()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto clean = [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "tape_grade", 0.0);
            for (const std::string_view name :
                 {"luma_softness", "sharpen", "chroma_softness", "chroma_shift_x", "chroma_shift_y", "chroma_wobble",
                  "luma_noise", "chroma_noise", "color_phase_noise", "dropouts", "tracking", "wobble", "line_jitter",
                  "head_switch", "head_switch_noise", "crease", "scanlines", "field_offset"})
            {
                set(fx, v, name, 0.0);
            }
        };
        check(run("f_vhs", src.view(), clean).max_diff < 1e-5, "f_vhs with every stage off is identity");

        double total = 0.0;
        for (double t = 0.0; t < 1.0; t += 0.125)
        {
            total += run("f_vhs", src.view(), none, t).max_diff;
        }
        check(total > 0.5, "f_vhs changes the clip at the defaults");
        check(run("f_vhs", src.view(), none, 1.25).sum_diff == run("f_vhs", src.view(), none, 1.25).sum_diff,
              "f_vhs is repeatable");
        check(run("f_vhs", src.view(), none, 1.25).sum_diff != run("f_vhs", src.view(), none, 1.25 + 1.0 / 24).sum_diff,
              "f_vhs noise changes every frame");
        check(run("f_vhs", src.view(), none, 1.25).sum_diff !=
                  run(
                      "f_vhs", src.view(),
                      [](const core::effect& fx, core::param_values& v) { set(fx, v, "seed", 0.5); }, 1.25)
                      .sum_diff,
              "f_vhs seed changes the noise");

        // a color shift alone moves color, not brightness
        const run_result shifted = run("f_vhs", src.view(), [&](const core::effect& fx, core::param_values& v) {
            clean(fx, v);
            set(fx, v, "chroma_shift_x", 0.05);
        });
        double luma_diff = 0.0;
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 4; x < 60; ++x)
            {
                const float* o = shifted.out.view().at(x, y);
                const float* i = src.view().at(x, y);
                const auto l = [](const float* c) { return 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]; };
                luma_diff = std::max(luma_diff, std::abs(l(o) - l(i)));
            }
        }
        check(shifted.max_diff > 0.05 && luma_diff < 1e-5, "f_vhs Chroma Shift moves only the color");

        // head switching bends only the bottom of the picture
        const run_result head = run("f_vhs", src.view(), [&](const core::effect& fx, core::param_values& v) {
            clean(fx, v);
            set(fx, v, "head_switch", 0.05);
            set(fx, v, "head_switch_height", 0.1);
        });
        double top = 0.0;
        double bottom = 0.0;
        for (int x = 0; x < 64; ++x)
        {
            for (int c = 0; c < 4; ++c)
            {
                top =
                    std::max(top, static_cast<double>(std::abs(head.out.view().at(x, 2)[c] - src.view().at(x, 2)[c])));
                bottom = std::max(
                    bottom, static_cast<double>(std::abs(head.out.view().at(x, 46)[c] - src.view().at(x, 46)[c])));
            }
        }
        check(top < 1e-5 && bottom > 0.05, "f_vhs Head Switch Shift moves only the bottom lines");

        // the deck display: white text over a black clip, the counter following time
        const core::buffer black = solid(core::rect{0, 0, 160, 120}, 0.0f);
        const auto display = [&](double status, bool counter, bool on_tape, double t) {
            return run(
                "f_vhs", black.view(),
                [&](const core::effect& fx, core::param_values& v) {
                    clean(fx, v);
                    set(fx, v, "osd_status", status);
                    set(fx, v, "osd_counter", counter ? 1.0 : 0.0);
                    set(fx, v, "osd_on_tape", on_tape ? 1.0 : 0.0);
                    set(fx, v, "osd_size", 0.05);
                },
                t);
        };
        const auto white = [](const run_result& r, core::rect area) {
            int n = 0;
            for (int y = area.y0; y < area.y1; ++y)
            {
                for (int x = area.x0; x < area.x1; ++x)
                {
                    n += r.out.view().at(x, y)[0] > 0.99f && r.out.view().at(x, y)[3] > 0.99f ? 1 : 0;
                }
            }
            return n;
        };
        const core::rect status_area{0, 0, 160, 40};
        const core::rect counter_area{0, 80, 160, 120};
        check(white(display(0, false, false, 0.25), core::rect{0, 0, 160, 120}) == 0, "f_vhs draws no text when off");
        check(white(display(1, false, false, 0.25), status_area) > 20, "f_vhs draws the Play status");
        check(white(display(2, false, false, 0.25), status_area) > 20 &&
                  white(display(2, false, false, 0.75), status_area) == 0,
              "f_vhs Pause blinks");
        check(display(0, true, false, 0.25).sum_diff != display(0, true, false, 1.25).sum_diff &&
                  white(display(0, true, false, 0.25), counter_area) > 20,
              "f_vhs counter follows time");
        check(white(display(1, false, true, 0.25), status_area) > 0, "f_vhs text on tape still shows");

        // padding around the source (an upstream effect that grows the layer) leaves the frame's look alone
        {
            const core::effect& fx = *effects::catalog::find("f_vhs");
            core::param_values v(fx.params);
            clean(fx, v);
            set(fx, v, "head_switch", 0.05);
            set(fx, v, "head_switch_height", 0.1);
            set(fx, v, "scanlines", 0.5);
            set(fx, v, "lines", 12.0);
            set(fx, v, "osd_status", 1.0);
            set(fx, v, "osd_counter", 1.0);
            constexpr int PAD = 20;
            core::buffer padded(core::rect{-PAD, -PAD, 64 + PAD, 48 + PAD}, 4);
            for (int y = 0; y < 48; ++y)
            {
                std::copy_n(src.view().at(0, y), 64 * 4, padded.view().at(0, y));
            }
            const auto render = [&](const core::image& in) {
                core::buffer out(in.bounds, 4);
                core::render_args args;
                args.src = in;
                args.dst = out.view();
                args.params = &v;
                args.geometry = centered_frame(64, 48);
                args.time = 1.5;
                fx.render(args);
                return out;
            };
            const core::buffer plain = render(src.view());
            const core::buffer grown = render(padded.view());
            double diff = 0.0;
            for (int y = 0; y < 48; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        diff = std::max(
                            diff, static_cast<double>(std::abs(plain.view().at(x, y)[c] - grown.view().at(x, y)[c])));
                    }
                }
            }
            check(diff < 1e-5, "f_vhs places its lines, head switching and display in the frame, not the source");
        }

        // the extremes of the speeds and sizes render
        check(run("f_vhs", src.view(),
                  [](const core::effect& fx, core::param_values& v) {
                      set(fx, v, "lines", 1.0);
                      set(fx, v, "crease", 1.0);
                      set(fx, v, "crease_speed", 0.0);
                      set(fx, v, "tracking_height", 0.0);
                      set(fx, v, "noise_size", 0.0001);
                      set(fx, v, "dropouts", 1.0);
                      set(fx, v, "vertical_jitter", 1000.0);
                  }).max_diff >= 0.0,
              "f_vhs renders at its extremes");
    }

    static void liquid_glasses()
    {
        const core::buffer src = card(64, 48);
        const auto none = [](const core::effect&, core::param_values&) {};
        const auto clear = [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "tint_opacity", 0.0);
            set(fx, v, "saturation", 1.0);
            set(fx, v, "highlight", 0.0);
        };
        const auto same = [&](const core::buffer& out, int x, int y) {
            return std::ranges::all_of(std::views::iota(0, 4), [&](int c) {
                return std::abs(out.view().at(x, y)[c] - src.view().at(x, y)[c]) < 1e-5f;
            });
        };

        check(run("f_liquidglass", src.view(),
                  [&](const core::effect& fx, core::param_values& v) {
                      clear(fx, v);
                      set(fx, v, "roundness", 0.0);
                      set(fx, v, "refraction", 0.0);
                  }).max_diff < 1e-5,
              "f_liquidglass with no rounding, bending or light leaves the clip alone");
        check(run("f_liquidglass", src.view(),
                  [&](const core::effect& fx, core::param_values& v) {
                      clear(fx, v);
                      set(fx, v, "roundness", 0.0);
                      set(fx, v, "bevel", 0.0);
                  }).max_diff < 1e-5,
              "f_liquidglass with no bevel has no rim to bend");
        const run_result defaults = run("f_liquidglass", src.view(), none);
        check(defaults.max_diff > 0.05, "f_liquidglass changes the clip at the defaults");
        check(defaults.sum_diff == run("f_liquidglass", src.view(), none).sum_diff, "f_liquidglass is repeatable");
        check(defaults.out.view().at(0, 0)[3] < 0.5f && defaults.out.view().at(32, 0)[3] > 0.9f,
              "f_liquidglass rounds the clip's corners");
        check(same(run("f_liquidglass", src.view(), clear).out, 32, 24),
              "f_liquidglass clear glass leaves the flat middle alone");

        const run_result huge = run("f_liquidglass", src.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "bevel", 1000.0);
            set(fx, v, "roundness", 1000.0);
            set(fx, v, "frost", 1000.0);
            set(fx, v, "refraction", 1000.0);
        });
        check(core::finite(huge.out.view().at(32, 24)[0]), "f_liquidglass renders huge params within the layer");

        // the glass is the clip's own alpha: transparent stays transparent and gets a rim of its own
        core::buffer half = card(64, 48);
        for (int y = 0; y < 48; ++y)
        {
            std::fill_n(half.view().at(0, y), 32 * 4, 0.0f);
        }
        const run_result halved = run("f_liquidglass", half.view(), none);
        check(halved.out.view().at(10, 24)[3] == 0.0f && halved.out.view().at(34, 24)[0] != half.view().at(34, 24)[0],
              "f_liquidglass follows the clip's alpha");

        // a faint clip keeps its opacity and still gets a rim
        core::buffer faint = card(64, 48);
        for (int y = 0; y < 48; ++y)
        {
            for (float& c : std::span<float>(faint.view().at(0, y), std::size_t{64} * 4))
            {
                c *= 0.3f;
            }
        }
        const run_result fainted = run("f_liquidglass", faint.view(), none);
        check(std::abs(fainted.out.view().at(32, 24)[3] - 0.3f) < 1e-4f &&
                  fainted.out.view().at(1, 24)[0] != faint.view().at(1, 24)[0],
              "f_liquidglass keeps a faint clip's opacity and rim");
    }

    // a NaN pixel (built from its bits, so fast-math builds keep it) takes the lowest output level
    static void dither_nan()
    {
        core::buffer src = card(16, 16);
        src.view().at(5, 5)[0] = std::bit_cast<float>(0x7fc00000U);
        const run_result r = run("f_dither", src.view(), [](const core::effect&, core::param_values&) {});
        check(core::finite(r.out.view().at(4, 4)[1]), "f_dither renders a source holding NaN");
    }

    // float footage can hold NaN, infinities and values too bright to square, which mustn't send a render out of bounds
    static void wild_pixels()
    {
        // built from their bits, so fast-math builds keep them
        for (const std::uint32_t bits : {0x7fc00000U, 0x7f800000U, 0xff800000U, 0x7149f2caU, 0xf149f2caU})
        {
            core::buffer src = card(96, 64);
            src.view().at(40, 30)[1] = std::bit_cast<float>(bits);
            for (const core::effect* fx : effects::catalog::all())
            {
                const core::param_values values(fx->params);
                const core::buffer out(src.view().bounds, 4);
                core::render_args args;
                args.src = src.view();
                args.dst = out.view();
                args.frame_at = [&](int) { return core::buffer::copy_of(src.view()); };
                args.params = &values;
                args.geometry = centered_frame(96, 64);
                args.time = 0.5;
                args.mask = &src.view();
                args.background = &src.view();
                fx->render(args);
            }
        }
    }

    // Interp mode shares one padded transform between layers, which has to fit the widest of them
    static void negative_defocus_widths()
    {
        const core::buffer src = card(96, 64);
        core::buffer z(src.view().bounds, 4);
        for (int y = 0; y < 64; ++y)
        {
            for (int x = 0; x < 96; ++x)
            {
                std::fill_n(z.view().at(x, y), 4, static_cast<float>(x) / 95.0f);
            }
        }
        const auto widths = [](double rel) {
            return [rel](const core::effect& fx, core::param_values& v) {
                set(fx, v, "width_rel_near", rel);
                set(fx, v, "width_rel_far", rel);
            };
        };
        const run_result wide = run("f_zdefocus", src.view(), widths(2.0), 0.0, &z.view());
        const run_result flipped = run("f_zdefocus", src.view(), widths(-2.0), 0.0, &z.view());
        check(std::ranges::equal(floats(wide.out.view()), floats(flipped.out.view()),
                                 [](float a, float b) { return std::abs(a - b) < 1e-4f; }),
              "f_zdefocus blurs by the size of a negative width");
    }

    // rounds to -2 as a double and to -3 as a float
    static void shifts_short_of_half()
    {
        const core::buffer src = card(32, 16);
        const core::effect& fx = *effects::catalog::find("f_timedisplace");
        core::param_values values(fx.params);
        for (const core::param& p : fx.params)
        {
            if (p.name.find("time_shift") != std::string_view::npos && p.kind == core::param_kind::scalar)
            {
                set(fx, values, p.name, -2.49999999);
            }
        }
        const core::buffer out(src.view().bounds, 4);
        std::set<int> read;
        core::render_args args;
        args.src = src.view();
        args.dst = out.view();
        args.params = &values;
        args.geometry = centered_frame(32, 16);
        args.time = 1.0;
        args.background = &src.view();
        args.mask = &src.view();
        args.frame_at = [&](int offset) {
            read.insert(offset);
            return core::buffer::copy_of(src.view());
        };
        const std::vector<int> asked = fx.offsets(values, args.frame_number());
        fx.render(args);
        check(!read.empty() &&
                  std::ranges::all_of(read, [&](int n) { return std::ranges::find(asked, n) != asked.end(); }),
              "f_timedisplace reads the frames it asked for");
        check(std::ranges::equal(floats(out.view()), floats(src.view())), "f_timedisplace leaves no pixel empty");
    }

    // values far past the sliders but still allowed, which mustn't send a render out of bounds
    static void extreme_values()
    {
        struct flare_case
        {
            double widths;
            double length;
            double rays;
            double rotate;
        };
        const core::buffer src = card(192, 108);
        const core::effect& flare = *effects::catalog::find("f_lensflare");
        // elements wider than an int holds, then more rays and turns than a float counts
        for (const flare_case& c : {flare_case{1e6, 1e6, 1.0, 0.0}, flare_case{1.0, 20.0, 667475.0, 802320.0},
                                    flare_case{1.0, 20.0, 548690.7625, -116.2343648}})
        {
            core::param_values values(flare.params);
            constexpr double SUN = 4.0;
            set(flare, values, "lens", SUN);
            set(flare, values, "scale_widths", c.widths);
            set(flare, values, "rays_length", c.length);
            set(flare, values, "rays_num_scale", c.rays);
            set(flare, values, "rays_rotate", c.rotate);
            // a render window starting right of 0
            const core::buffer out(core::rect{96, 0, 192, 108}, 4);
            core::render_args args;
            args.src = src.view();
            args.dst = out.view();
            args.params = &values;
            args.geometry = centered_frame(192, 108);
            flare.render(args);
            check(std::ranges::all_of(floats(out.view()), [](float v) { return core::finite(v); }),
                  "f_lensflare renders extreme sizes and ray counts");
        }

        // a blur of any width leaves a flat picture as it is
        const core::buffer flat = solid(core::rect{0, 0, 60, 38}, 0.5f);
        const run_result blurred = run("f_zblur", flat.view(), [](const core::effect& fx, core::param_values& v) {
            set(fx, v, "focal_depth", -1e6);
            set(fx, v, "blur_rel_y", 1e6);
            set(fx, v, "width_rel_far", 20.0);
        });
        check(blurred.max_diff < 1e-3, std::format("f_zblur keeps a flat picture (off by {})", blurred.max_diff));
    }

    // images with one side of zero length
    static void flat_images()
    {
        const core::buffer src = card(60, 40);
        const auto render = [&](std::string_view name, const core::image& from, const core::image& lens) {
            const core::effect& fx = *effects::catalog::find(name);
            const core::param_values values(fx.params);
            const core::buffer out = solid(src.view().bounds, 1e4f);
            core::render_args args;
            args.src = from;
            args.dst = out.view();
            args.params = &values;
            args.geometry = centered_frame(60, 40);
            args.background = &lens;
            fx.render(args);
            return core::buffer::copy_of(out.view());
        };
        for (const core::rect& none : {core::rect{0, 20, 60, 20}, core::rect{30, 0, 30, 40}})
        {
            const core::buffer empty(none, 4);
            for (const std::string_view name : {"f_distort", "f_distortblur", "f_distortchroma", "f_distortrgb"})
            {
                const core::buffer out = render(name, src.view(), empty.view());
                check(std::ranges::equal(floats(out.view()), floats(src.view()),
                                         [](float a, float b) { return std::abs(a - b) < 1e-3f; }),
                      std::format("{} distorts nothing by an empty lens", name));
            }
            const core::buffer out = render("f_glowaura", empty.view(), empty.view());
            check(std::ranges::all_of(floats(out.view()), [](float v) { return v == 0.0f; }),
                  "f_glowaura of nothing is nothing");
        }
    }
} // namespace functional_fx_suite::tests::effects_test

int main()
{
    functional_fx_suite::tests::effects_test::param_tables();
    functional_fx_suite::tests::effects_test::identities();
    functional_fx_suite::tests::effects_test::behaviour();
    functional_fx_suite::tests::effects_test::glows();
    functional_fx_suite::tests::effects_test::tones_and_edges();
    functional_fx_suite::tests::effects_test::stylize();
    functional_fx_suite::tests::effects_test::damage();
    functional_fx_suite::tests::effects_test::masks();
    functional_fx_suite::tests::effects_test::background();
    functional_fx_suite::tests::effects_test::samples();
    functional_fx_suite::tests::effects_test::offset_bounds();
    functional_fx_suite::tests::effects_test::output_past_source();
    functional_fx_suite::tests::effects_test::edge_extends();
    functional_fx_suite::tests::effects_test::warps();
    functional_fx_suite::tests::effects_test::generators();
    functional_fx_suite::tests::effects_test::flares();
    functional_fx_suite::tests::effects_test::time_warps();
    functional_fx_suite::tests::effects_test::time_displaces();
    functional_fx_suite::tests::effects_test::motion_detects();
    functional_fx_suite::tests::effects_test::motion_warps();
    functional_fx_suite::tests::effects_test::retimes();
    functional_fx_suite::tests::effects_test::non_finite_shifts();
    functional_fx_suite::tests::effects_test::slit_scans();
    functional_fx_suite::tests::effects_test::datamoshes();
    functional_fx_suite::tests::effects_test::screens();
    functional_fx_suite::tests::effects_test::flow_vectors();
    functional_fx_suite::tests::effects_test::melts();
    functional_fx_suite::tests::effects_test::bit_shifts();
    functional_fx_suite::tests::effects_test::fogs();
    functional_fx_suite::tests::effects_test::shake_depths();
    functional_fx_suite::tests::effects_test::vhs_tapes();
    functional_fx_suite::tests::effects_test::dither_nan();
    functional_fx_suite::tests::effects_test::liquid_glasses();
    functional_fx_suite::tests::effects_test::wild_pixels();
    functional_fx_suite::tests::effects_test::negative_defocus_widths();
    functional_fx_suite::tests::effects_test::shifts_short_of_half();
    functional_fx_suite::tests::effects_test::extreme_values();
    functional_fx_suite::tests::effects_test::flat_images();
    return functional_fx_suite::tests::finish("");
}
