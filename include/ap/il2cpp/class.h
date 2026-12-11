#pragma once

#include "ap/math.h"
#include "ap/mem/mem.h"
#include "ap/mem/offset.h"
#include <cstdint>
#include <utility>
#include <vector>

namespace ap::il2cpp {

using vector3 = ap::vec3;
using vector2 = ap::vec2;

namespace detail {
struct pcamera {
    mem::offval<float[16], 0x100> matrix;
    mem::offsettable _;
};
} // namespace detail

struct camera {
    mem::ptrval<detail::pcamera, 0x10> camera;
    mem::offsettable _;

    inline static int width = 0;
    inline static int height = 0;

    // 投影到屏幕坐标。返回 false 表示这个点在镜头背后 / 矩阵还没读到，
    // 此时 old 版本会返回 (-1,-1) 这个哨兵值，正常点也可能正好落在那里。
    bool try_to_screen_point(vector3 world, vector2 &out) const noexcept {
        const auto &m = camera->matrix;

        // World -> Clip
        const float clip_x =
            world.x * m[0] + world.y * m[4] + world.z * m[8] + m[12];
        const float clip_y =
            world.x * m[1] + world.y * m[5] + world.z * m[9] + m[13];
        const float clip_w =
            world.x * m[3] + world.y * m[7] + world.z * m[11] + m[15];

        if (clip_w <= 0.0001f)
            return false;

        const float ndc_x = clip_x / clip_w;
        const float ndc_y = clip_y / clip_w;

        out = {(ndc_x + 1.f) * 0.5f * static_cast<float>(width),
               (1.f - ndc_y) * 0.5f * static_cast<float>(height)};
        return true;
    }

    vector2 to_screen_point(vector3 world) const noexcept {
        vector2 out{};
        try_to_screen_point(world, out);
        return out;
    }
};

template <typename T> struct list {
    std::vector<T> array;
    std::vector<std::uintptr_t> addrs;

    int size;
};

} // namespace ap::il2cpp

namespace ap::mem {

template <typename T> struct handle_traits<il2cpp::list<T>> {
    std::uintptr_t array_addr;

    template <typename Handle, typename... Args>
    void operator()(std::uintptr_t addr, il2cpp::list<T> &val,
                    const Handle &handle, Args &&...args) noexcept {
        handle_traits<int>()(addr + 0x18, val.size, handle,
                             std::forward<Args>(args)...);
        if (val.size == 0)
            return;

        handle_traits<std::uintptr_t>()(addr + 0x10, array_addr, handle,
                                        std::forward<Args>(args)...);

        val.array.resize(val.size);
        val.addrs.resize(val.size);
        for (int i = 0; i < val.size; i++) {
            std::uintptr_t &obj = val.addrs[i];
            handle_traits<std::uintptr_t>()(array_addr + 0x20 + i * 0x8, obj,
                                            handle,
                                            std::forward<Args>(args)...);

            handle_traits<T>()(obj, val.array[i], handle,
                               std::forward<Args>(args)...);
        }
    }
};
} // namespace ap::mem
