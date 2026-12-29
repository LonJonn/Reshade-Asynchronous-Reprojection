// E134: isolate Latewarp from the presenter. Run with the GPU to yourself.
// latewarp_probe <310.7 directory> <log directory> <job file>
// File format: little-endian uint32 width, height, then tightly packed pixels. Colour, optional premultiplied
// UI and output are RGBA16F, reversed depth is R32F, optional mask is R8. Motion is zero. One command per line:
//   new      release the feature (reset history)
//   drop     release the feature and clear cached textures
//   eval colour depth ui|- mask|- rendered output|- target_view source_view projection
//   time repetitions colour depth ui|- mask|- rendered label target_view source_view projection
// Paths without spaces. rendered=1 includes registration. Each matrix is 16 floats, row vectors.
#include "presenter/latewarp/latewarp12.hpp"
#include "support/gpu_test_helpers.hpp"
#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>

namespace {
using namespace fw_test;
using Texture = ComPtr<ID3D12Resource>;
constexpr auto kColour = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr auto kOutput = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

struct Probe : GpuContext {
    std::map<std::string, Texture> cache;
    Texture output, motion, ui, readback;
    ComPtr<ID3D12QueryHeap> stamps;
    UINT64 frequency = 0;
    fw::Latewarp12 warp;

    Probe() {
        init();
        const D3D12_QUERY_HEAP_DESC desc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
        FW_TEST_NEED(SUCCEEDED(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&stamps))));
        FW_TEST_NEED(SUCCEEDED(queue->GetTimestampFrequency(&frequency)) && frequency);
        readback = make(D3D12_HEAP_TYPE_READBACK, buffer_desc(16), D3D12_RESOURCE_STATE_COPY_DEST);
    }
    template<class Pixel>
    ID3D12Resource* load(const std::string& path, DXGI_FORMAT format) {
        auto& t = cache[path];
        if (!t) {
            std::ifstream file(path, std::ios::binary);
            UINT size[2]{};
            file.read(reinterpret_cast<char*>(size), sizeof(size));
            const UINT w = size[0], h = size[1];
            FW_TEST_NEED(file && w && h && w <= 16384 && h <= 16384);
            std::vector<Pixel> px(size_t(w) * h);
            file.read(reinterpret_cast<char*>(px.data()), std::streamsize(px.size() * sizeof(Pixel)));
            FW_TEST_NEED(file && file.peek() == EOF);
            t = upload_texture<Pixel>(format, w, h, [&](UINT x, UINT y) { return px[y * w + x]; });
        }
        FW_TEST_NEED(t->GetDesc().Format == format);
        return t.Get();
    }
    static bool fits(ID3D12Resource* t, const fw::Rect2& r) {
        return t && t->GetDesc().Width == r.w && t->GetDesc().Height == r.h;
    }
    ID3D12Resource* blank(Texture& t, const fw::Rect2& r, DXGI_FORMAT format) {
        if (!fits(t.Get(), r))
            t = upload_texture<UINT>(format, r.w, r.h, [](UINT, UINT) { return 0u; });
        return t.Get();
    }
    double measure(const fw::LatewarpInputs& in, bool rendered, const fw::Latewarp12::Mat4& target,
                   const fw::Latewarp12::Mat4& source, const fw::Latewarp12::Mat4& projection) {
        list->EndQuery(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if (!warp.evaluate(list.Get(), in, rendered, target, source, projection)) {
            std::fprintf(stderr, "%s\n", warp.status().c_str());
            std::exit(1);
        }
        list->EndQuery(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), 0);
        go();
        FW_TEST_NEED(SUCCEEDED(device->GetDeviceRemovedReason()));
        UINT64* q = nullptr;
        FW_TEST_NEED(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&q))));
        const double ms = double(q[1] - q[0]) * 1000 / double(frequency);
        readback->Unmap(0, nullptr);
        return ms;
    }
    void execute(const std::string& line) {
        std::istringstream s(line);
        std::string op, c, z, u, m, out;
        if (!(s >> op) || op.front() == '#') return;
        if (op == "new" || op == "drop") {
            warp.release_feature();
            if (op == "drop") cache.clear();
            return;
        }
        int n = 1, rendered = 0;
        if (op == "time") s >> n;
        else FW_TEST_NEED(op == "eval");
        s >> c >> z >> u >> m >> rendered >> out;
        fw::Latewarp12::Mat4 target{}, source{}, projection{};
        for (auto* mat : {&target, &source, &projection})
            for (float& v : *mat) s >> v;
        FW_TEST_NEED(s && n > 0 && (rendered == 0 || rendered == 1));
        fw::LatewarpInputs in;
        in.backbuffer = in.hudless = load<UINT64>(c, kColour);
        in.depth = load<float>(z, DXGI_FORMAT_R32_FLOAT);
        auto desc = in.hudless->GetDesc();
        const auto depth = in.depth->GetDesc();
        in.color_rect = {0, 0, UINT(desc.Width), desc.Height};
        in.depth_rect = {0, 0, UINT(depth.Width), depth.Height};
        in.motion = blank(motion, in.depth_rect, DXGI_FORMAT_R16G16_FLOAT);
        in.ui = u == "-" ? blank(ui, in.color_rect, DXGI_FORMAT_R8G8B8A8_UNORM) : load<UINT64>(u, kColour);
        in.ui_premultiplied = u != "-";
        FW_TEST_NEED(fits(in.ui, in.color_rect));
        if (m != "-") {
            in.no_warp_mask = load<BYTE>(m, DXGI_FORMAT_R8_UNORM);
            in.mask_rect = in.color_rect;
            FW_TEST_NEED(fits(in.no_warp_mask, in.mask_rect));
        }
        if (!fits(output.Get(), in.color_rect)) {
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            output = make(D3D12_HEAP_TYPE_DEFAULT, desc, kOutput);
        }
        in.output = output.Get();
        std::vector<double> ms;
        for (int i = 0; i < n; ++i) ms.push_back(measure(in, rendered != 0, target, source, projection));
        if (op == "time") {
            std::sort(ms.begin(), ms.end());
            std::printf("time %s %ux%u rendered %d: median %.4f ms, least %.4f, p90 %.4f (%d)\n",
                        out.c_str(), in.color_rect.w, in.color_rect.h, rendered, ms[ms.size()/2], ms.front(), ms[ms.size()*9/10], n);
        } else if (out != "-") {
            const auto px = read_texture<UINT64>(output.Get(), kOutput);
            std::ofstream file(out, std::ios::binary);
            const UINT size[] = {in.color_rect.w, in.color_rect.h};
            file.write(reinterpret_cast<const char*>(size), sizeof(size));
            file.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size() * sizeof(UINT64)));
            file.close();
            FW_TEST_NEED(file);
        }
    }
};
}  // namespace

int main(int argc, char** argv) {
    FW_TEST_NEED(argc == 4);
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    std::ifstream job(argv[3]);
    FW_TEST_NEED(job);
    Probe probe;
    if (!probe.warp.initialize(probe.device.Get(), argv[1], argv[2])) {
        std::fprintf(stderr, "%s\n", probe.warp.status().c_str());
        return 1;
    }
    for (std::string line; std::getline(job, line);) probe.execute(line);
    FW_TEST_NEED(job.eof());
    std::puts("DONE 0 failed");
    return 0;
}
