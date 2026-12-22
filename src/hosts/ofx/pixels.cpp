#include "hosts/ofx/pixels.hpp"
#include "core/parallel.hpp"
#include "hosts/pixel_rows.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace functional_fx_suite::hosts::ofx::pixels
{
    template <class Channel> static Channel* host_row(const host_image& img, int ofx_y)
    {
        return reinterpret_cast<Channel*>(static_cast<char*>(img.data) +
                                          static_cast<std::ptrdiff_t>(ofx_y - img.y1) * img.row_bytes);
    }

    template <class Channel> static void read_rows(const host_image& img, const core::image& dst, float scale)
    {
        const int width = img.x2 - img.x1;
        core::parallel::for_range(img.y1, img.y2, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                const Channel* s = host_row<const Channel>(img, y);
                float* d = dst.at(img.x1, -1 - y);
                if (img.components == 4)
                {
                    pixel_rows::read<pixel_rows::RGBA>(s, d, width, scale, img.premultiplied);
                    continue;
                }
                for (int x = 0; x < width; ++x, d += 4)
                {
                    std::fill_n(d, 4, static_cast<float>(s[x]) * scale);
                }
            }
        });
    }

    template <class Channel>
    static void write_rows(const core::image& src, const host_image& img, const core::rect& window, float white)
    {
        core::parallel::for_range(window.y0, window.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                Channel* d =
                    host_row<Channel>(img, -1 - y) + (static_cast<std::ptrdiff_t>(window.x0 - img.x1) * img.components);
                const float* s = src.at(window.x0, y);
                if (img.components == 4)
                {
                    pixel_rows::write<pixel_rows::RGBA>(s, d, window.width(), white, img.premultiplied);
                    continue;
                }
                for (int x = 0; x < window.width(); ++x)
                {
                    d[x] = pixel_rows::to_channel<Channel>(s[(x * 4) + 3], white);
                }
            }
        });
    }

    static void check_components(const host_image& img)
    {
        if (img.data == nullptr || (img.components != 1 && img.components != 4))
        {
            throw std::runtime_error("unsupported image layout");
        }
    }

    core::image view(const host_image& img)
    {
        check_components(img);
        constexpr std::ptrdiff_t FLOAT = sizeof(float);
        if (img.bit_depth != depth::real || img.components != 4 || !img.premultiplied || img.row_bytes % FLOAT != 0 ||
            reinterpret_cast<std::uintptr_t>(img.data) % alignof(float) != 0 || img.x2 <= img.x1 || img.y2 <= img.y1)
        {
            return {};
        }
        // the core's rows go down, so its first one is the host's last
        return core::image{host_row<float>(img, img.y2 - 1), to_core(img.x1, img.y1, img.x2, img.y2),
                           -(img.row_bytes / FLOAT), 4};
    }

    core::buffer read(const host_image& img)
    {
        check_components(img);
        core::buffer out = core::buffer::uninitialized(to_core(img.x1, img.y1, img.x2, img.y2), 4);
        switch (img.bit_depth)
        {
        case depth::byte:
            read_rows<std::uint8_t>(img, out.view(), 1.0f / 255.0f);
            break;
        case depth::word:
            read_rows<std::uint16_t>(img, out.view(), 1.0f / 65535.0f);
            break;
        case depth::real:
            read_rows<float>(img, out.view(), 1.0f);
            break;
        }
        return out;
    }

    void write(const core::image& src, const host_image& dst, core::rect window)
    {
        check_components(dst);
        const core::rect host = to_core(dst.x1, dst.y1, dst.x2, dst.y2);
        window = window.intersected(host).intersected(src.bounds);
        if (window.empty())
        {
            return;
        }
        switch (dst.bit_depth)
        {
        case depth::byte:
            write_rows<std::uint8_t>(src, dst, window, 255.0f);
            break;
        case depth::word:
            write_rows<std::uint16_t>(src, dst, window, 65535.0f);
            break;
        case depth::real:
            write_rows<float>(src, dst, window, 1.0f);
            break;
        }
    }
} // namespace functional_fx_suite::hosts::ofx::pixels
