#include "core/buffer.hpp"
#include "core/memory.hpp"
#include "core/finite.hpp"
#include "core/param_values.hpp"
#include "effects/catalog.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace functional_fx_suite::tools::fxrender
{
    struct options
    {
        std::string effect;
        std::string in;
        std::string out;
        int width = 960;
        int height = 540;
        double time = 0.0;
        double fps = 24.0;
        bool list_params = false;
        std::vector<std::pair<std::string, std::string>> assignments;
    };

    static constexpr std::string_view USAGE = R"(usage: fxrender <effect> [options] [name=value ...]
  --in <file.ppm>    input image (binary P6, or P7 PAM with alpha); default is a synthetic test
                     card. A run of '#' (clip_####.ppm) numbers a sequence: frame =
                     round(time * fps), and effects that read other frames load their numbers;
                     missing files are transparent
  --out <file.ppm>   output image; a .pam extension keeps alpha; default <effect>.ppm
  --size <W>x<H>     test card size (default 960x540)
  --time <seconds>   render time (default 0)
  --fps <rate>       frame rate (default 24)
  --params           print the parameter table as markdown and exit
Vectors take comma-separated values (center=0.1,0.2); choices take their index.
)";

    // the catalog's match names under an "Effects:" heading, wrapped to about 100 columns
    static void print_effects(std::ostream& out)
    {
        std::string line = "Effects:";
        for (const core::effect* fx : effects::catalog::all())
        {
            if (line.size() + 1 + fx->match_name.size() > 100)
            {
                out << line << '\n';
                line = std::string(8, ' ');
            }
            line += ' ';
            line += fx->match_name;
        }
        out << line << '\n';
    }

    static double parse_number(std::string_view s)
    {
        // strtod rather than std::from_chars: Apple's libc++ has no floating-point from_chars
        const std::string str(s);
        char* end = nullptr;
        errno = 0;
        const double v = str.empty() || std::isspace(static_cast<unsigned char>(str.front())) || str.front() == '+'
                             ? 0.0
                             : std::strtod(str.c_str(), &end);
        // ERANGE also flags underflow, which returns a usable tiny or zero value; only overflow is an error. Hex
        // floats weren't numbers to from_chars, so they aren't here either
        const bool hex = str.find_first_of("xX") != std::string::npos;
        if (end == nullptr || end != str.c_str() + str.size() || hex || (errno == ERANGE && !core::finite(v)))
        {
            throw std::invalid_argument(std::format("not a number: '{}'", s));
        }
        return v;
    }

    static options parse(int argc, char** argv)
    {
        const std::vector<std::string_view> args(argv + 1, argv + argc);
        if (args.empty())
        {
            throw std::invalid_argument("missing effect name");
        }
        options o;
        o.effect = args[0];
        for (std::size_t i = 1; i < args.size(); ++i)
        {
            const std::string_view a = args[i];
            const auto next = [&]() -> std::string_view {
                if (i + 1 >= args.size())
                {
                    throw std::invalid_argument(std::format("{} needs a value", a));
                }
                return args[++i];
            };
            if (a == "--in")
            {
                o.in = next();
            }
            else if (a == "--out")
            {
                o.out = next();
            }
            else if (a == "--time")
            {
                o.time = parse_number(next());
            }
            else if (a == "--fps")
            {
                o.fps = parse_number(next());
            }
            else if (a == "--params")
            {
                o.list_params = true;
            }
            else if (a == "--size")
            {
                const std::string_view s = next();
                const auto x = s.find('x');
                if (x == std::string_view::npos)
                {
                    throw std::invalid_argument("--size expects WxH");
                }
                o.width = static_cast<int>(parse_number(s.substr(0, x)));
                o.height = static_cast<int>(parse_number(s.substr(x + 1)));
            }
            else if (const auto eq = a.find('='); eq != std::string_view::npos)
            {
                o.assignments.emplace_back(a.substr(0, eq), a.substr(eq + 1));
            }
            else
            {
                throw std::invalid_argument(std::format("unknown argument '{}'", a));
            }
        }
        if (o.width <= 0 || o.height <= 0 || o.fps <= 0.0)
        {
            throw std::invalid_argument("size and fps must be positive");
        }
        if (o.out.empty())
        {
            o.out = o.effect + ".ppm";
        }
        return o;
    }

    static void print_params(const core::effect& fx)
    {
        static constexpr std::array KIND_NAMES{"scalar", "toggle", "choice", "color", "point", "group", "group end"};
        std::cout << std::format("## {}\n\n| Label | Name | Kind | Default | Range | Slider |\n", fx.name)
                  << "|---|---|---|---|---|---|\n";
        for (const core::param& p : fx.params)
        {
            if (p.kind == core::param_kind::group_end)
            {
                continue;
            }
            const bool vector = p.kind == core::param_kind::color || p.kind == core::param_kind::point;
            const std::string def =
                vector ? std::format("{}, {}, {}", p.def[0], p.def[1], p.def[2]) : std::format("{}", p.def[0]);
            std::string range = std::format("{} .. {}", p.min, p.max);
            if (p.kind == core::param_kind::choice)
            {
                // '|' would split the markdown cell
                range = p.choices;
                std::ranges::replace(range, '|', '/');
            }
            std::cout << std::format("| {} | `{}` | {} | {} | {} | {} .. {} |\n", p.label, p.name,
                                     KIND_NAMES[static_cast<int>(p.kind)], def, range, p.slider_min, p.slider_max);
        }
    }

    static void apply_assignments(const core::effect& fx, const options& o, core::param_values& values)
    {
        for (const auto& [name, text] : o.assignments)
        {
            const auto it = std::ranges::find(fx.params, name, &core::param::name);
            if (it == fx.params.end())
            {
                throw std::invalid_argument(std::format("{} has no parameter '{}'", fx.name, name));
            }
            core::param_values::value v{};
            std::string_view rest = text;
            for (std::size_t c = 0; c < v.size() && !rest.empty(); ++c)
            {
                const auto comma = rest.find(',');
                v[c] = parse_number(rest.substr(0, comma));
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            }
            if (it->kind != core::param_kind::color && it->kind != core::param_kind::point)
            {
                v = {v[0], v[0], v[0]};
            }
            values.set(static_cast<std::size_t>(it - fx.params.begin()), v);
        }
    }

    // grey ramp with bright spots and a checker, enough to judge every effect; the spots drift right `frame` frames
    // from now
    static core::buffer test_card(int width, int height, int frame)
    {
        core::buffer card(core::rect{0, 0, width, height}, 4);
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                const double u = (x + 0.5) / width;
                const double v = (y + 0.5) / width; // square units so spots are round
                const bool checker = ((x / 40) + (y / 40)) % 2 == 0;
                const double drift = 0.02 * frame;
                const double spot = std::exp(-std::pow(std::hypot(u - 0.35 - drift, v - 0.22) / 0.06, 2.0));
                const double spot2 = std::exp(-std::pow(std::hypot(u - 0.7 - drift, v - 0.34) / 0.03, 2.0));
                float* p = card.view().at(x, y);
                const double base = 0.15 + 0.25 * u + (checker ? 0.08 : 0.0);
                p[0] = static_cast<float>(base + spot + 0.3 * spot2);
                p[1] = static_cast<float>(base * 0.9 + 0.9 * spot + spot2);
                p[2] = static_cast<float>(base * 1.1 + 0.6 * spot + 0.5 * spot2);
                p[3] = 1.0f;
            }
        }
        return card;
    }

    // binary P6 PPM, or P7 PAM with straight (unpremultiplied) RGB_ALPHA or RGB
    static core::buffer read_ppm(const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        std::string magic;
        int w = 0;
        int h = 0;
        int depth = 3;
        int maxval = 0;
        f >> magic;
        if (magic == "P7")
        {
            for (std::string key; f >> key && key != "ENDHDR";)
            {
                if (key.starts_with('#'))
                {
                    f.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
                    continue;
                }
                std::string value;
                f >> value;
                int* field = key == "WIDTH" ? &w : key == "HEIGHT" ? &h : key == "DEPTH" ? &depth : &maxval;
                if (key == "WIDTH" || key == "HEIGHT" || key == "DEPTH" || key == "MAXVAL")
                {
                    *field = std::atoi(value.c_str());
                }
            }
        }
        else
        {
            f >> w >> h >> maxval;
        }
        f.get();
        if (!f || (magic != "P6" && magic != "P7") || w <= 0 || h <= 0 || maxval != 255 || (depth != 3 && depth != 4))
        {
            throw std::runtime_error(std::format("{}: expected an 8-bit binary P6 PPM or RGB(A) P7 PAM", path));
        }
        const auto channels = static_cast<std::size_t>(depth);
        std::vector<unsigned char> bytes(static_cast<std::size_t>(w) * h * channels);
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f)
        {
            throw std::runtime_error(std::format("{}: truncated pixel data", path));
        }
        core::buffer img(core::rect{0, 0, w, h}, 4);
        for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i)
        {
            float* p = img.view().data + i * 4;
            const unsigned char* b = bytes.data() + i * channels;
            p[3] = channels == 4 ? b[3] / 255.0f : 1.0f;
            for (int c = 0; c < 3; ++c)
            {
                p[c] = b[c] / 255.0f * p[3];
            }
        }
        return img;
    }

    // the first run of '#' in `pattern` replaced by the zero-padded frame number
    static std::string frame_path(std::string pattern, int frame)
    {
        const auto first = pattern.find('#');
        if (first == std::string::npos)
        {
            return pattern;
        }
        const auto last = pattern.find_first_not_of('#', first);
        const std::size_t width = (last == std::string::npos ? pattern.size() : last) - first;
        return pattern.replace(first, width, std::format("{:0{}}", frame, width));
    }

    // a .pam path gets straight RGBA (P7); anything else gets P6 with premultiplied rgb as-is, i.e. over black
    static void write_ppm(const std::string& path, const core::image& img)
    {
        std::string ext = std::filesystem::path(path).extension().string();
        std::ranges::transform(ext, ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const bool pam = ext == ".pam";
        const int channels = pam ? 4 : 3;
        std::ofstream f(path, std::ios::binary);
        f << (pam ? std::format("P7\nWIDTH {}\nHEIGHT {}\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                                img.bounds.width(), img.bounds.height())
                  : std::format("P6\n{} {}\n255\n", img.bounds.width(), img.bounds.height()));
        std::vector<unsigned char> row(static_cast<std::size_t>(img.bounds.width()) * channels);
        const auto byte = [](float v) {
            return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        };
        for (int y = img.bounds.y0; y < img.bounds.y1; ++y)
        {
            for (int x = img.bounds.x0; x < img.bounds.x1; ++x)
            {
                const float* p = img.at(x, y);
                unsigned char* out = row.data() + static_cast<std::size_t>(x - img.bounds.x0) * channels;
                // light added past alpha (flares, glows) raises alpha so the PAM over black matches the P6
                const float a = std::clamp(std::max({p[3], p[0], p[1], p[2]}), 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c)
                {
                    out[c] = byte(pam ? (a > 0.0f ? p[c] / a : 0.0f) : p[c]);
                }
                if (pam)
                {
                    out[3] = byte(a);
                }
            }
            f.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
        }
        if (!f)
        {
            throw std::runtime_error(std::format("{}: write failed", path));
        }
    }

    static int run(int argc, char** argv)
    {
        const options o = parse(argc, argv);
        const core::effect* fx = effects::catalog::find(o.effect);
        if (fx == nullptr)
        {
            throw std::invalid_argument(std::format("unknown effect '{}'", o.effect));
        }
        if (o.list_params)
        {
            print_params(*fx);
            return 0;
        }
        core::param_values values(fx->params);
        apply_assignments(*fx, o, values);

        core::render_args args;
        args.time = o.time;
        args.frame_duration = 1.0 / o.fps;
        const int frame = args.frame_number();
        const core::buffer src = o.in.empty() ? test_card(o.width, o.height, 0) : read_ppm(frame_path(o.in, frame));
        const std::vector<int> offsets = fx->offsets(values, frame);
        args.frame_at = [&](int offset) {
            if (std::ranges::find(offsets, offset) == offsets.end())
            {
                return core::buffer{};
            }
            const std::string path = frame_path(o.in, frame + offset);
            return o.in.empty()                    ? test_card(o.width, o.height, offset)
                   : std::filesystem::exists(path) ? read_ppm(path)
                                                   : core::buffer{};
        };
        const core::rect bounds = src.view().bounds;
        const core::memory::reuse keep;
        const core::buffer dst = core::buffer::uninitialized(bounds, 4);
        args.src = src.view();
        args.dst = dst.view();
        args.params = &values;
        args.geometry = core::frame{bounds.width() * 0.5, bounds.height() * 0.5, static_cast<double>(bounds.width()),
                                    static_cast<double>(bounds.height())};
        fx->render(args);
        write_ppm(o.out, dst.view());
        return 0;
    }
} // namespace functional_fx_suite::tools::fxrender

int main(int argc, char** argv)
{
    try
    {
        return functional_fx_suite::tools::fxrender::run(argc, argv);
    }
    catch (const std::exception& e)
    {
        std::cerr << "fxrender: " << e.what() << "\n\n" << functional_fx_suite::tools::fxrender::USAGE;
        functional_fx_suite::tools::fxrender::print_effects(std::cerr);
        return 1;
    }
}
