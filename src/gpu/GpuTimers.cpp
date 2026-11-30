#include "gpu/GpuTimers.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>

using Microsoft::WRL::ComPtr;

namespace oot::gpu {

namespace {
constexpr size_t kLatency = 5; // frames in flight before a slot is reused
constexpr size_t kMarks = static_cast<size_t>(GpuMark::Count);
} // namespace

struct GpuTimers::Impl {
    struct Slot {
        ComPtr<ID3D11Query> disjoint;
        std::array<ComPtr<ID3D11Query>, kMarks> stamps;
        std::array<bool, kMarks> issued{};
        bool inFlight = false;
    };

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    std::array<Slot, kLatency> slots;
    size_t writeIdx = 0;
    size_t readIdx = 0;
    int current = -1; // slot being recorded this frame, -1 when the frame is not timed
    GpuFrameTimings latest{};
    bool available = false;
};

GpuTimers& GpuTimers::Instance() noexcept {
    static GpuTimers instance;
    return instance;
}

void GpuTimers::Init(ID3D11Device* device, ID3D11DeviceContext* context) noexcept {
    Shutdown();
    if (device == nullptr || context == nullptr) {
        return;
    }
    mImpl = new Impl();
    mImpl->device = device;
    mImpl->context = context;

    D3D11_QUERY_DESC disjointDesc{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    D3D11_QUERY_DESC stampDesc{ D3D11_QUERY_TIMESTAMP, 0 };
    for (auto& slot : mImpl->slots) {
        if (FAILED(device->CreateQuery(&disjointDesc, slot.disjoint.GetAddressOf()))) {
            Shutdown();
            return;
        }
        for (auto& q : slot.stamps) {
            if (FAILED(device->CreateQuery(&stampDesc, q.GetAddressOf()))) {
                Shutdown();
                return;
            }
        }
    }
    mImpl->available = true;
}

void GpuTimers::Shutdown() noexcept {
    delete mImpl;
    mImpl = nullptr;
}

bool GpuTimers::IsAvailable() const noexcept {
    return mImpl != nullptr && mImpl->available;
}

void GpuTimers::CollectReady() noexcept {
    Impl& s = *mImpl;
    while (s.readIdx != s.writeIdx) {
        Impl::Slot& slot = s.slots[s.readIdx % kLatency];
        if (!slot.inFlight) {
            ++s.readIdx;
            continue;
        }
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (s.context->GetData(slot.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
            return; // oldest frame not finished on the GPU yet: newer ones cannot be either
        }
        std::array<uint64_t, kMarks> t{};
        bool ok = !dj.Disjoint && dj.Frequency > 0;
        for (size_t i = 0; ok && i < kMarks; ++i) {
            ok = s.context->GetData(slot.stamps[i].Get(), &t[i], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH) ==
                 S_OK;
        }
        if (ok) {
            const double toMs = 1000.0 / static_cast<double>(dj.Frequency);
            auto span = [&](GpuMark a, GpuMark b) {
                const uint64_t ta = t[static_cast<size_t>(a)];
                const uint64_t tb = t[static_cast<size_t>(b)];
                return tb >= ta ? static_cast<double>(tb - ta) * toMs : 0.0;
            };
            s.latest.valid = true;
            s.latest.totalMs = span(GpuMark::FrameBegin, GpuMark::FrameEnd);
            s.latest.shadowMs = span(GpuMark::FrameBegin, GpuMark::ShadowEnd);
            s.latest.scene3dMs = span(GpuMark::ShadowEnd, GpuMark::PostBegin);
            s.latest.aoMs = span(GpuMark::PostBegin, GpuMark::AoEnd);
            s.latest.postMs = span(GpuMark::AoEnd, GpuMark::HudBegin);
            s.latest.hudMs = span(GpuMark::HudBegin, GpuMark::FrameEnd);
        }
        slot.inFlight = false;
        ++s.readIdx;
    }
}

void GpuTimers::BeginFrame() noexcept {
    if (!IsAvailable()) {
        return;
    }
    Impl& s = *mImpl;
    CollectReady();
    Impl::Slot& slot = s.slots[s.writeIdx % kLatency];
    if (slot.inFlight) {
        s.current = -1; // GPU is more than kLatency frames behind: skip timing this frame
        return;
    }
    s.current = static_cast<int>(s.writeIdx % kLatency);
    slot.issued.fill(false);
    s.context->Begin(slot.disjoint.Get());
    s.context->End(slot.stamps[static_cast<size_t>(GpuMark::FrameBegin)].Get());
    slot.issued[static_cast<size_t>(GpuMark::FrameBegin)] = true;
}

void GpuTimers::Mark(GpuMark mark) noexcept {
    if (!IsAvailable() || mImpl->current < 0 || mark == GpuMark::FrameBegin || mark == GpuMark::FrameEnd) {
        return;
    }
    Impl::Slot& slot = mImpl->slots[static_cast<size_t>(mImpl->current)];
    for (size_t i = 1; i <= static_cast<size_t>(mark); ++i) {
        if (!slot.issued[i]) {
            mImpl->context->End(slot.stamps[i].Get());
            slot.issued[i] = true;
        }
    }
}

void GpuTimers::EndFrame() noexcept {
    if (!IsAvailable() || mImpl->current < 0) {
        return;
    }
    Impl& s = *mImpl;
    Impl::Slot& slot = s.slots[static_cast<size_t>(s.current)];
    for (size_t i = 1; i < kMarks; ++i) {
        if (!slot.issued[i]) {
            s.context->End(slot.stamps[i].Get());
            slot.issued[i] = true;
        }
    }
    s.context->End(slot.disjoint.Get());
    slot.inFlight = true;
    ++s.writeIdx;
    s.current = -1;
}

GpuFrameTimings GpuTimers::Latest() const noexcept {
    return mImpl != nullptr ? mImpl->latest : GpuFrameTimings{};
}

} // namespace oot::gpu
