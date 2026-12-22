#include "core/buffer.hpp"
#include "core/memory.hpp"
#include "core/noise.hpp"
#include "core/param_values.hpp"
#include "effects/catalog.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// times every effect, and compares renders between two builds of the suite: --dump writes each case's pixels, --compare
// renders them again and reports the largest difference
namespace functional_fx_suite::tools::fxbench
{
    static constexpr std::string_view USAGE = R"(usage: fxbench [options] [effect ...]
  --size <W>x<H>   frame size (default 1920x1080)
  --repeat <n>     renders per timing, the fastest counts (default 3)
  --all            every param at its slider ends and every option, not just the defaults
  --only <text>    only the cases whose name holds <text>
  --mask           connect the mask input for the default case
  --dump <dir>     write the rendered pixels
  --compare <dir>  compare against pixels written by --dump at the same size
  --tolerance <v>  with --compare, list the cases differing by more than this (default 0.002)
)";

    struct options
    {
        int width = 1920;
        int height = 1080;
        int repeat = 3;
        bool all = false;
        bool mask = false;
        std::string only;
        std::string dump;
        std::string compare;
        double tolerance = 0.002;
        std::vector<std::string> effects;
    };

    struct test_case
    {
        std::string name;
        core::param_values values;
        bool mask = false;
        bool background = false;
        bool window = false; // a render window inside a source away from the origin
    };

    static double number(std::string_view s)
    {
        return std::strtod(std::string(s).c_str(), nullptr);
    }

    static options parse(int argc, char** argv)
    {
        options o;
        const std::vector<std::string_view> args(argv + 1, argv + argc);
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            const std::string_view a = args[i];
            const auto next = [&]() -> std::string {
                if (i + 1 >= args.size())
                {
                    throw std::invalid_argument(std::format("{} needs a value", a));
                }
                return std::string(args[++i]);
            };
            if (a == "--size")
            {
                const std::string s = next();
                const auto x = s.find('x');
                if (x == std::string::npos)
                {
                    throw std::invalid_argument("--size expects WxH");
                }
                o.width = static_cast<int>(number(s.substr(0, x)));
                o.height = static_cast<int>(number(s.substr(x + 1)));
            }
            else if (a == "--repeat")
            {
                o.repeat = std::max(1, static_cast<int>(number(next())));
            }
            else if (a == "--all")
            {
                o.all = true;
            }
            else if (a == "--mask")
            {
                o.mask = true;
            }
            else if (a == "--only")
            {
                o.only = next();
            }
            else if (a == "--dump")
            {
                o.dump = next();
            }
            else if (a == "--compare")
            {
                o.compare = next();
            }
            else if (a == "--tolerance")
            {
                o.tolerance = number(next());
            }
            else if (a.starts_with("--"))
            {
                throw std::invalid_argument(std::format("unknown option '{}'", a));
            }
            else
            {
                o.effects.emplace_back(a);
            }
        }
        if (o.width <= 0 || o.height <= 0)
        {
            throw std::invalid_argument("size must be positive");
        }
        return o;
    }

    static double noise_at(int x, int y, int frame)
    {
        return core::noise::signed_unit(
            core::noise::combine(core::noise::combine(static_cast<std::uint32_t>(frame), static_cast<std::uint32_t>(x)),
                                 static_cast<std::uint32_t>(y)));
    }

    // soft shapes, hard edges, fine noise, super-whites and partly transparent areas, `frame` frames from now
    static core::buffer card(const core::rect& r, int frame)
    {
        core::buffer out(r, 4);
        const double w = r.width();
        const double h = r.height();
        for (int y = r.y0; y < r.y1; ++y)
        {
            for (int x = r.x0; x < r.x1; ++x)
            {
                const double u = (x - r.x0 + 0.5) / w;
                const double v = (y - r.y0 + 0.5) / w;
                const double drift = 0.004 * frame;
                const double spot = std::exp(-std::pow(std::hypot(u - 0.35 - drift, v - 0.2) / 0.05, 2.0));
                const double lamp = std::hypot(u - 0.72 + drift, v - 0.33) < 0.02 ? 1.6 : 0.0;
                const double bars = std::sin(u * 60.0 + v * 25.0) > 0.4 ? 0.25 : 0.0;
                const double grain = noise_at(x - r.x0, y - r.y0, frame) * 0.06;
                const double soft = core::noise::fbm_2d(7, (u + drift) * 9.0, v * 9.0, 4);
                const double alpha =
                    std::clamp(1.4 - 1.2 * std::hypot((u - 0.5) * 1.6, (v - 0.5 * h / w) * 2.2), 0.0, 1.0);
                float* p = out.view().at(x, y);
                p[0] = static_cast<float>((0.1 + 0.5 * soft + spot + lamp + bars * 0.5 + grain) * alpha);
                p[1] = static_cast<float>((0.15 + 0.4 * soft + 0.7 * spot + lamp * 0.8 + grain) * alpha);
                p[2] = static_cast<float>((0.3 + 0.3 * u + 0.2 * spot + lamp * 0.5 + bars + grain) * alpha);
                p[3] = static_cast<float>(alpha);
            }
        }
        return out;
    }

    static std::vector<test_case> cases(const core::effect& fx, const options& o)
    {
        const core::param_values defaults(fx.params);
        std::vector<test_case> out;
        out.push_back({.name = "default", .values = defaults, .mask = o.mask});
        if (!o.all)
        {
            return out;
        }
        out.push_back({.name = "window", .values = defaults, .window = true});
        if (!fx.mask_input.empty())
        {
            out.push_back({.name = "mask", .values = defaults, .mask = true});
        }
        if (!fx.background_input.empty())
        {
            out.push_back({.name = "background", .values = defaults, .background = true});
        }
        for (std::size_t i = 0; i < fx.params.size(); ++i)
        {
            const core::param& p = fx.params[i];
            const auto add = [&](std::string_view label, const core::param_values::value& v) {
                test_case c{.name = std::format("{}={}", p.name, label), .values = defaults};
                // a param grayed out by its controlling choice only shows with a choice that uses it
                if (p.enable_param >= 0)
                {
                    const auto e = static_cast<std::size_t>(p.enable_param);
                    for (int k = 0; k < fx.params[e].choice_count(); ++k)
                    {
                        if (p.enabled_for(k))
                        {
                            const double kd = k;
                            c.values.set(e, {kd, kd, kd});
                            break;
                        }
                    }
                }
                c.values.set(i, v);
                c.mask =
                    p.name.find("mask") != std::string_view::npos || p.name.find("matte") != std::string_view::npos;
                out.push_back(std::move(c));
            };
            switch (p.kind)
            {
            case core::param_kind::scalar:
                add("min", {p.slider_min, p.slider_min, p.slider_min});
                add("max", {p.slider_max, p.slider_max, p.slider_max});
                break;
            case core::param_kind::toggle: {
                const double t = p.def[0] >= 0.5 ? 0.0 : 1.0;
                add("flip", {t, t, t});
                break;
            }
            case core::param_kind::choice:
                for (int k = 0; k < p.choice_count(); ++k)
                {
                    const double kd = k;
                    add(std::format("{}", k), {kd, kd, kd});
                }
                break;
            case core::param_kind::color:
                add("tint", {0.9, 0.35, 0.6});
                break;
            case core::param_kind::point:
                add("off", {0.13, -0.09, 0});
                break;
            case core::param_kind::group_begin:
            case core::param_kind::group_end:
                break;
            }
        }
        return out;
    }

    struct comparison
    {
        double max = 0;
        double mean = 0;
        double over = 0; // share of values differing by more than 1/255
    };

    static comparison compare(const std::string& path, const core::image& img)
    {
        const auto n = static_cast<std::size_t>(img.bounds.width()) * img.bounds.height() * 4;
        std::vector<float> want(n);
        std::ifstream f(path, std::ios::binary);
        f.read(reinterpret_cast<char*>(want.data()), static_cast<std::streamsize>(n * sizeof(float)));
        if (!f)
        {
            throw std::runtime_error(std::format("{}: missing or of another size", path));
        }
        comparison r;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double d = std::abs(static_cast<double>(img.data[i]) - want[i]);
            r.max = d <= r.max ? r.max : d; // NaN sticks
            r.mean += d;
            r.over += d > 1.0 / 255.0 ? 1.0 : 0.0;
        }
        r.mean /= static_cast<double>(n);
        r.over /= static_cast<double>(n);
        return r;
    }

    static int run(int argc, char** argv)
    {
        const options o = parse(argc, argv);
        const core::rect full{0, 0, o.width, o.height};
        const core::rect moved{-37, -23, o.width - 37, o.height - 23};
        const core::buffer src = card(full, 0);
        const core::buffer src_moved = card(moved, 0);
        const core::buffer side = card(full, 5);
        std::map<std::pair<int, int>, core::buffer> others; // frames at other times, by left edge and offset
        int bad = 0;
        double total_ms = 0;
        for (const core::effect* fx : effects::catalog::all())
        {
            const std::string_view name = fx->match_name;
            if (!o.effects.empty() &&
                std::ranges::none_of(o.effects, [&](const std::string& e) { return name == e || name.substr(2) == e; }))
            {
                continue;
            }
            for (const test_case& c : cases(*fx, o))
            {
                if (c.name.find(o.only) == std::string::npos)
                {
                    continue;
                }
                const core::image& in = c.window ? src_moved.view() : src.view();
                const core::rect out_rect =
                    c.window ? core::rect{moved.x0 + 11, moved.y0 + 9, moved.x1 - o.width / 3, moved.y1 - o.height / 4}
                             : full;
                core::render_args args;
                args.src = in;
                args.params = &c.values;
                args.geometry = core::frame{(in.bounds.x0 + in.bounds.x1) * 0.5, (in.bounds.y0 + in.bounds.y1) * 0.5,
                                            static_cast<double>(o.width), static_cast<double>(o.height)};
                args.time = 1.5;
                args.mask = c.mask ? &side.view() : nullptr;
                args.background = c.background ? &side.view() : nullptr;
                args.params_at = [&](double) { return c.values; };
                double read_ms = 0;
                args.frame_at = [&](int offset) {
                    const auto t0 = std::chrono::steady_clock::now();
                    // drawn once per offset
                    core::buffer& drawn = others[{in.bounds.x0, offset}];
                    if (drawn.view_if_set() == nullptr)
                    {
                        drawn = card(in.bounds, offset);
                    }
                    core::buffer b = core::buffer::copy_of(drawn.view());
                    read_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    return b;
                };
                double best = 1e30;
                core::buffer dst;
                for (int r = 0; r < o.repeat; ++r)
                {
                    read_ms = 0;
                    // as the hosts render: blocks are kept for the length of a frame
                    dst = core::buffer();
                    const auto t0 = std::chrono::steady_clock::now();
                    const core::memory::reuse keep;
                    dst = core::buffer::uninitialized(out_rect, 4);
                    args.dst = dst.view();
                    fx->render(args);
                    best = std::min(
                        best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() -
                                  read_ms);
                }
                total_ms += best;
                const std::string file = std::format("{}.{}.raw", name, c.name);
                if (!o.dump.empty())
                {
                    std::filesystem::create_directories(o.dump);
                    const core::image& d = dst.view();
                    std::ofstream f(std::filesystem::path(o.dump) / file, std::ios::binary);
                    f.write(reinterpret_cast<const char*>(d.data),
                            static_cast<std::streamsize>(static_cast<std::size_t>(d.bounds.width()) *
                                                         d.bounds.height() * 4 * sizeof(float)));
                }
                std::string verdict;
                if (!o.compare.empty())
                {
                    const comparison d = compare((std::filesystem::path(o.compare) / file).string(), dst.view());
                    const bool ok = d.max <= o.tolerance;
                    bad += ok ? 0 : 1;
                    verdict = std::format("  max {:.6f}  mean {:.7f}  over {:.5f}{}", d.max, d.mean, d.over,
                                          ok ? "" : "  DIFFERS");
                    if (ok && o.all)
                    {
                        continue;
                    }
                }
                if (o.dump.empty())
                {
                    std::cout << std::format("{:<18} {:<28} {:>9.2f} ms{}\n", name, c.name, best, verdict);
                }
            }
        }
        std::cout << std::format("total {:.1f} ms", total_ms);
        if (!o.compare.empty())
        {
            std::cout << std::format(", {} case(s) over tolerance", bad);
        }
        std::cout << '\n';
        return bad == 0 ? 0 : 1;
    }
} // namespace functional_fx_suite::tools::fxbench

int main(int argc, char** argv)
{
    try
    {
        return functional_fx_suite::tools::fxbench::run(argc, argv);
    }
    catch (const std::exception& e)
    {
        std::cerr << "fxbench: " << e.what() << "\n\n" << functional_fx_suite::tools::fxbench::USAGE;
        return 1;
    }
}
