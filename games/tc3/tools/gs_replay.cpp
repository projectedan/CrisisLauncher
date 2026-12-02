// Offline diagnostic: replay TC3GSCAP v1 with the same software GS used by the game.
// No guest code, window, assets, or network needed beyond the user's local capture.
#include "runtime/gs/gs_cpu_backend.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

template<class T> T pod(const std::vector<uint8_t>& p, size_t offset = 0) {
    if (offset + sizeof(T) > p.size()) throw std::runtime_error("short record");
    T v; std::memcpy(&v, p.data() + offset, sizeof(v)); return v;
}
int main(int argc, char** argv) try {
    if (argc < 3) { std::cerr << "gs_replay capture.bin output-prefix [no-depth|flat]\n"; return 1; }
    const std::string mode = argc > 3 ? argv[3] : "reference";
    if (mode != "reference" && mode != "no-depth" && mode != "flat" && mode != "trace") throw std::runtime_error("unknown mode");
    std::ifstream in(argv[1], std::ios::binary);
    char magic[8]; uint32_t h[6];
    in.read(magic, 8); in.read(reinterpret_cast<char*>(h), sizeof(h));
    if (!in || std::memcmp(magic, "TC3GSCAP", 8) || h[0] != 1 || h[1] != sizeof(GSPrimitiveBatch) ||
        h[2] != sizeof(GSTransferCommand) || h[3] != sizeof(GSContext) || h[5] != 0x400000)
        throw std::runtime_error("incompatible capture header");
    std::vector<uint8_t> vram(h[5]); in.read(reinterpret_cast<char*>(vram.data()), vram.size());
    if (!in) throw std::runtime_error("short VRAM snapshot");
    GSCpuBackend gs; gs.Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
    uint32_t frame = 0, primitives = 0;
    for (;;) {
        uint8_t t; uint32_t n;
        if (!in.read(reinterpret_cast<char*>(&t), 1)) break;
        in.read(reinterpret_cast<char*>(&n), 4);
        if (!in || n > 64 * 1024 * 1024) throw std::runtime_error("bad record length");
        std::vector<uint8_t> p(n); in.read(reinterpret_cast<char*>(p.data()), n);
        if (!in) throw std::runtime_error("short record payload");
        switch (t) {
        case 1: {
            auto b = pod<GSPrimitiveBatch>(p);
            if (mode == "no-depth") b.state.context.test = (b.state.context.test & ~(3ull << 17)) | (1ull << 17);
            if (mode == "flat" && b.vertexCount == 3) {
                b.state.prim.tme = false; b.state.prim.abe = false;
                b.state.prim.fge = false;
                b.state.context.test &= ~1ull;
                for (auto& v : b.vertices) { v.r = 180; v.g = 180; v.b = 180; v.a = 128; }
            }
            gs.Submit(b);
            if (mode == "trace" && frame == 0) {
                static uint32_t oldZ = ~0u, oldC = ~0u;
                const auto& c = b.state.context;
                const auto z = gs.ReadVram(c.zbuf.psm, c.zbuf.zbp*32, c.frame.fbw, 320, 160);
                const auto color = gs.ReadVram(c.frame.psm, c.frame.fbp*32, c.frame.fbw, 320, 160);
                if (z != oldZ || color != oldC) {
                    std::cout << "sample prim=" << primitives << " type=" << int(b.state.prim.type) << " fbp=" << c.frame.fbp << " z=" << z << " rgba=" << std::hex << color << " test=" << c.test << std::dec << " srcZ=" << b.vertices[0].z << '\n';
                    oldZ=z; oldC=color;
                }
            }
            ++primitives; break;
        }
        case 2: gs.LoadClut(pod<GSTex0Reg>(p), pod<GSTexClutReg>(p, sizeof(GSTex0Reg))); break;
        case 3: gs.BeginTransfer(pod<GSTransferCommand>(p)); break;
        case 4: gs.UploadImage(p.data(), n); break;
        case 5: gs.Flush(); break;
        case 6: gs.TextureFlush(); break;
        case 7: {
            if (n != 64) throw std::runtime_error("bad present record");
            GSPresentationRequest r;
            uint64_t* fields[] = {&r.pmode, &r.smode2, &r.dispfb1, &r.display1, &r.dispfb2, &r.display2, &r.bgcolor, &r.vsyncTick};
            for (int i=0; i<8; ++i) *fields[i] = pod<uint64_t>(p, i*8);
            auto f = gs.Present(r);
            if (!f) throw std::runtime_error("no presented frame");
            const std::string path = std::string(argv[2]) + "_" + std::to_string(frame) + ".ppm";
            std::ofstream out(path, std::ios::binary);
            out << "P6\n" << f.width << ' ' << f.height << "\n255\n";
            uint32_t blue = 0;
            for (size_t i=0; i<size_t(f.width)*f.height*4; i+=4) {
                out.write(reinterpret_cast<const char*>(f.pixels.data()+i), 3);
                if (f.pixels[i] == 160 && f.pixels[i+1] == 200 && f.pixels[i+2] == 255) ++blue;
            }
            if (!out) throw std::runtime_error("cannot write output");
            std::cout << path << " " << f.width << 'x' << f.height << " primitives=" << primitives << " skyPixels=" << blue << '\n';
            ++frame; primitives = 0; break;
        }
        case 8: gs.ClearFramebuffer(pod<GSContext>(p), pod<uint32_t>(p, sizeof(GSContext))); break;
        case 9: {
            uint32_t v[6]; if (n != sizeof(v)) throw std::runtime_error("bad VRAM record");
            std::memcpy(v, p.data(), n); gs.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]); break;
        }
        case 10: gs.Reset(); break;
        case 11: { std::vector<uint8_t> bytes(pod<uint32_t>(p)); gs.ConsumeLocalToHostBytes(bytes.data(), static_cast<uint32_t>(bytes.size())); break; }
        default: throw std::runtime_error("unknown record type");
        }
    }
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
