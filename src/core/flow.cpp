#include "core/flow.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <cmath>

namespace functional_fx_suite::core::flow
{
    buffer measure(const image& now, const image& before, double finest_blur_px)
    {
        const rect& b = now.bounds;
        if (now.data == nullptr || before.data == nullptr || b.empty())
        {
            return {};
        }
        // the luma of `now`, then the earlier frame's, which is transparent past its bounds
        const buffer lumas(b, 2);
        parallel::for_pixels(b, [&](int x, int y) {
            const float* s = now.at(x, y);
            const float* e = before.bounds.contains(x, y) ? before.at(x, y) : nullptr;
            float* l = lumas.view().at(x, y);
            l[0] = color::luma(s[0], s[1], s[2]);
            l[1] = e != nullptr ? color::luma(e[0], e[1], e[2]) : 0.0f;
        });
        buffer flow(b, 2);
        const buffer warped(b, 1);
        const buffer tensor(b, 3);
        const buffer mismatch(b, 2);
        // coarse to fine Lucas-Kanade: each level blurs twice as much as the next and measures what the coarser left
        constexpr int LEVELS = 4;
        // a cut or flash reads as motion past any level's reach; the coarsest reach bounds it
        const double reach = finest_blur_px * std::exp2(LEVELS - 1);
        for (int l = LEVELS - 1; l >= 0; --l)
        {
            const double r = finest_blur_px * std::exp2(l);
            const buffer level = buffer::copy_of(lumas.view());
            const image& lv = level.view();
            blur::gaussian(lv, r, r, blur::edge::reflect);
            parallel::for_pixels(b, [&](int x, int y) {
                const float* f = flow.view().at(x, y);
                *warped.view().at(x, y) =
                    sample::bilinear(lv, x + 0.5 - f[0], y + 0.5 - f[1], sample::wrap::reflect)[1];
            });
            parallel::for_pixels(b, [&](int x, int y) {
                const auto [nx, ny] = edges::gradient(lv, x, y, 0);
                const auto [wx, wy] = edges::gradient(warped.view(), x, y, 0);
                // both gradients span two pixels, y up: their mean per pixel, y down
                const float ix = (nx + wx) / 4.0f;
                const float iy = -(ny + wy) / 4.0f;
                const float it = lv.at(x, y)[0] - *warped.view().at(x, y);
                float* t = tensor.view().at(x, y);
                t[0] = ix * ix;
                t[1] = ix * iy;
                t[2] = iy * iy;
                float* m = mismatch.view().at(x, y);
                m[0] = ix * it;
                m[1] = iy * it;
            });
            blur::gaussian(tensor.view(), r, r, blur::edge::reflect);
            blur::gaussian(mismatch.view(), r, r, blur::edge::reflect);

            // the regularizer is the squared gradient of a faint edge after the blur, so flat areas read as still
            constexpr double FAINT_EDGE = 0.02;
            const double lambda = std::pow(FAINT_EDGE / std::max(r, 1.0), 2.0);
            parallel::for_pixels(b, [&](int x, int y) {
                const float* t = tensor.view().at(x, y);
                const float* m = mismatch.view().at(x, y);
                float* f = flow.view().at(x, y);
                const double a = t[0] + lambda;
                const double c = t[2] + lambda;
                const double det = (a * c) - (static_cast<double>(t[1]) * t[1]);
                const double u = f[0] - (((c * m[0]) - (t[1] * m[1])) / det);
                const double w = f[1] - (((a * m[1]) - (t[1] * m[0])) / det);
                const double k = std::min(1.0, reach / std::max(std::hypot(u, w), 1e-9));
                f[0] = static_cast<float>(u * k);
                f[1] = static_cast<float>(w * k);
            });
        }
        return flow;
    }

    buffer measure_since(const render_args& args, int delay, double smoothness)
    {
        const buffer before = delay != 0 ? args.frame_at(-delay) : buffer{};
        return measure(args.src, before.view(), blur::amount_px(smoothness, args.geometry));
    }
} // namespace functional_fx_suite::core::flow
