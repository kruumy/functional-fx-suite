#include "hosts/ae/pixels.hpp"
#include "core/parallel.hpp"
#include "hosts/pixel_rows.hpp"
#include <cstddef>
#include <stdexcept>

namespace functional_fx_suite::hosts::ae::pixels
{
    // `Channel` is one of the four of a pixel, which lie in the order alpha, red, green, blue
    template <class Channel> static Channel* world_row(const PF_EffectWorld& world, int y)
    {
        return reinterpret_cast<Channel*>(static_cast<char*>(static_cast<void*>(world.data)) +
                                          static_cast<std::ptrdiff_t>(y) * world.rowbytes);
    }

    template <class Channel> static void read_rows(const PF_EffectWorld& world, const core::image& dst, float scale)
    {
        core::parallel::for_range(0, world.height, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                pixel_rows::read<pixel_rows::ARGB>(world_row<const Channel>(world, y),
                                                   dst.at(dst.bounds.x0, dst.bounds.y0 + y), world.width, scale, false);
            }
        });
    }

    template <class Channel> static void write_rows(const core::image& src, PF_EffectWorld& world, float white)
    {
        core::parallel::for_range(0, world.height, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                pixel_rows::write<pixel_rows::ARGB>(src.at(src.bounds.x0, src.bounds.y0 + y),
                                                    world_row<Channel>(world, y), world.width, white, false);
            }
        });
    }

    // the converters see pixels as four channels in a row
    static_assert(sizeof(PF_Pixel8) == 4 * sizeof(A_u_char) && offsetof(PF_Pixel8, alpha) == 0 &&
                  offsetof(PF_Pixel8, blue) == 3 * sizeof(A_u_char));
    static_assert(sizeof(PF_Pixel16) == 4 * sizeof(A_u_short) && offsetof(PF_Pixel16, alpha) == 0 &&
                  offsetof(PF_Pixel16, blue) == 3 * sizeof(A_u_short));
    static_assert(sizeof(PF_PixelFloat) == 4 * sizeof(float) && offsetof(PF_PixelFloat, alpha) == 0 &&
                  offsetof(PF_PixelFloat, blue) == 3 * sizeof(float));

    core::buffer read(const PF_EffectWorld& world, PF_PixelFormat format, core::rect bounds)
    {
        if (bounds.width() != world.width || bounds.height() != world.height)
        {
            throw std::logic_error("bounds don't match the world size");
        }
        core::buffer out = core::buffer::uninitialized(bounds, 4);
        switch (format)
        {
        case PF_PixelFormat_ARGB32:
            read_rows<A_u_char>(world, out.view(), 1.0f / PF_MAX_CHAN8);
            break;
        case PF_PixelFormat_ARGB64:
            read_rows<A_u_short>(world, out.view(), 1.0f / PF_MAX_CHAN16);
            break;
        case PF_PixelFormat_ARGB128:
            read_rows<float>(world, out.view(), 1.0f);
            break;
        default:
            throw std::runtime_error("unsupported pixel format");
        }
        return out;
    }

    void write(const core::image& src, PF_EffectWorld& world, PF_PixelFormat format)
    {
        if (src.bounds.width() != world.width || src.bounds.height() != world.height)
        {
            throw std::logic_error("image doesn't match the world size");
        }
        switch (format)
        {
        case PF_PixelFormat_ARGB32:
            write_rows<A_u_char>(src, world, PF_MAX_CHAN8);
            break;
        case PF_PixelFormat_ARGB64:
            write_rows<A_u_short>(src, world, PF_MAX_CHAN16);
            break;
        case PF_PixelFormat_ARGB128:
            write_rows<float>(src, world, 1.0f);
            break;
        default:
            throw std::runtime_error("unsupported pixel format");
        }
    }
} // namespace functional_fx_suite::hosts::ae::pixels
