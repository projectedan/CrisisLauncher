// GS capture: a GSRasterBackend that sits in front of upstream's software back end, forwards every call to it and,
// for a window of frames, records each call to a file and counts what the game asks of the GS.
//
// Two uses: (1) measure TC3's GS workload before the Vulkan back end is designed (primitive types, framebuffers,
// texture formats, blend modes, transfers, display setup); (2) a later replay tool feeds the recorded calls to the
// software and Vulkan back ends and diffs the pictures.
//
// TC3_GS_CAPTURE="start_seconds,frames" (unset = off, nothing is wrapped). Writes, next to the other logs:
//   logs\gs_capture.bin   header, VRAM snapshot at the first frame, then one record per back-end call
//   logs\gs_stats.txt     per-frame counts and tables over the captured frames
// A frame is one Present (one VSync).

#include "game_overrides.h"
#include "ps2_runtime.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace
{
    static_assert(std::is_trivially_copyable_v<GSPrimitiveBatch>, "batch is recorded as raw bytes");
    static_assert(std::is_trivially_copyable_v<GSTransferCommand>, "transfer is recorded as raw bytes");
    static_assert(std::is_trivially_copyable_v<GSContext>, "context is recorded as raw bytes");

    // Record types in gs_capture.bin. Each record: u8 type, u32 payload size, payload.
    enum RecordType : uint8_t
    {
        RecSubmit = 1,        // GSPrimitiveBatch
        RecLoadClut = 2,      // GSTex0Reg, GSTexClutReg
        RecBeginTransfer = 3, // GSTransferCommand
        RecUploadImage = 4,   // raw bytes
        RecFlush = 5,
        RecTextureFlush = 6,
        RecPresent = 7,       // GSPresentationRequest (POD part: registers only, see writePresent)
        RecClear = 8,         // GSContext, u32 rgba
        RecWriteVram = 9,     // u32 psm, base, bw, x, y, value
        RecReset = 10,
        RecLocalToHost = 11,  // u32 bytes consumed
    };

    struct StatsFrame
    {
        uint32_t prims[8] = {};
        uint32_t textured = 0;
        uint32_t blended = 0;
        uint32_t transfers = 0;
        uint64_t uploadBytes = 0;
        uint32_t cluts = 0;
        uint32_t clears = 0;
        uint32_t writeVram = 0;
        uint32_t flushes = 0;
        uint32_t textureFlushes = 0;
        uint64_t pmode = 0, smode2 = 0, dispfb1 = 0, display1 = 0, dispfb2 = 0, display2 = 0;
        uint32_t presentedW = 0, presentedH = 0, presentedFbp = 0;
    };

    class CaptureBackend final : public GSRasterBackend
    {
    public:
        CaptureBackend(double startSeconds, uint32_t frames)
            : m_inner(std::make_unique<GSCpuBackend>()),
              m_startSeconds(startSeconds),
              m_frames(frames),
              m_t0(std::chrono::steady_clock::now())
        {
        }

        ~CaptureBackend() override { finish(); }

        void Initialize(uint8_t *vram, uint32_t vramSize) override { m_inner->Initialize(vram, vramSize); }
        void Reset() override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                record(RecReset, nullptr, 0);
            }
            m_inner->Reset();
        }

        void Submit(const GSPrimitiveBatch &batch) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    writeRecord(RecSubmit, &batch, sizeof(batch));
                    countPrimitive(batch);
                }
            }
            m_inner->Submit(batch);
        }

        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    uint8_t buf[sizeof(tex0) + sizeof(texclut)];
                    std::memcpy(buf, &tex0, sizeof(tex0));
                    std::memcpy(buf + sizeof(tex0), &texclut, sizeof(texclut));
                    writeRecord(RecLoadClut, buf, sizeof(buf));
                    ++m_cur.cluts;
                }
            }
            m_inner->LoadClut(tex0, texclut);
        }

        void BeginTransfer(const GSTransferCommand &command) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    writeRecord(RecBeginTransfer, &command, sizeof(command));
                    ++m_cur.transfers;
                    const auto &b = command.bitbltbuf;
                    const auto key = std::make_tuple(command.direction, b.dbp, b.dbw, static_cast<uint32_t>(b.dpsm),
                                                     static_cast<uint32_t>(command.trxreg.rrw),
                                                     static_cast<uint32_t>(command.trxreg.rrh));
                    ++m_transfers[key];
                }
            }
            m_inner->BeginTransfer(command);
        }

        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    writeRecord(RecUploadImage, data, sizeBytes);
                    m_cur.uploadBytes += sizeBytes;
                }
            }
            m_inner->UploadImage(data, sizeBytes);
        }

        void Flush() override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    writeRecord(RecFlush, nullptr, 0);
                    ++m_cur.flushes;
                }
            }
            m_inner->Flush();
        }

        void TextureFlush() override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    writeRecord(RecTextureFlush, nullptr, 0);
                    ++m_cur.textureFlushes;
                }
            }
            m_inner->TextureFlush();
        }

        void Sync(GSSyncReason reason) override { m_inner->Sync(reason); }

        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            PresentationFrame frame = m_inner->Present(request);
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_done)
                return frame;
            if (!m_recording)
            {
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_t0).count();
                if (t >= m_startSeconds)
                    begin();
                return frame;
            }

            writePresent(request);
            m_cur.pmode = request.pmode;
            m_cur.smode2 = request.smode2;
            m_cur.dispfb1 = request.dispfb1;
            m_cur.display1 = request.display1;
            m_cur.dispfb2 = request.dispfb2;
            m_cur.display2 = request.display2;
            m_cur.presentedW = frame.width;
            m_cur.presentedH = frame.height;
            m_cur.presentedFbp = frame.sourceFbp;
            m_framesDone.push_back(m_cur);
            m_cur = StatsFrame{};
            if (m_framesDone.size() >= m_frames)
                finishUnlocked();
            return frame;
        }

        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    uint8_t buf[sizeof(context) + 4];
                    std::memcpy(buf, &context, sizeof(context));
                    std::memcpy(buf + sizeof(context), &rgba, 4);
                    writeRecord(RecClear, buf, sizeof(buf));
                    ++m_cur.clears;
                }
            }
            return m_inner->ClearFramebuffer(context, rgba);
        }

        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            const uint32_t n = m_inner->ConsumeLocalToHostBytes(dst, maxBytes);
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording && n != 0u)
                {
                    writeRecord(RecLocalToHost, &n, 4);
                    m_localToHostBytes += n;
                }
            }
            return n;
        }

        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            return m_inner->ReadVram(psm, base, bw, x, y);
        }

        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_recording)
                {
                    const uint32_t v[6] = {psm, base, bw, x, y, value};
                    writeRecord(RecWriteVram, v, sizeof(v));
                    ++m_cur.writeVram;
                }
            }
            m_inner->WriteVram(psm, base, bw, x, y, value);
        }

        void SnapshotVram(std::vector<uint8_t> &out) const override { m_inner->SnapshotVram(out); }
        GSTransferSnapshot GetTransferSnapshot() const override { return m_inner->GetTransferSnapshot(); }

    private:
        void begin()
        {
            m_file = std::fopen("..\\..\\logs\\gs_capture.bin", "wb");
            if (!m_file)
            {
                std::cerr << "[tc3] gs capture: cannot open logs\\gs_capture.bin" << std::endl;
                m_done = true;
                return;
            }
            std::vector<uint8_t> vram;
            m_inner->SnapshotVram(vram);
            const char magic[8] = {'T', 'C', '3', 'G', 'S', 'C', 'A', 'P'};
            const uint32_t header[6] = {1u,
                                        static_cast<uint32_t>(sizeof(GSPrimitiveBatch)),
                                        static_cast<uint32_t>(sizeof(GSTransferCommand)),
                                        static_cast<uint32_t>(sizeof(GSContext)),
                                        static_cast<uint32_t>(sizeof(GSPresentationRequest)),
                                        static_cast<uint32_t>(vram.size())};
            std::fwrite(magic, 1, sizeof(magic), m_file);
            std::fwrite(header, 1, sizeof(header), m_file);
            std::fwrite(vram.data(), 1, vram.size(), m_file);
            m_recording = true;
            std::cerr << "[tc3] gs capture: recording " << m_frames << " frames" << std::endl;
        }

        void record(RecordType type, const void *data, uint32_t size)
        {
            if (m_recording)
                writeRecord(type, data, size);
        }

        void writeRecord(RecordType type, const void *data, uint32_t size)
        {
            std::lock_guard<std::recursive_mutex> lock(m_fileMutex);
            if (!m_file)
                return;
            const uint8_t t = type;
            std::fwrite(&t, 1, 1, m_file);
            std::fwrite(&size, 4, 1, m_file);
            if (size != 0u)
                std::fwrite(data, 1, size, m_file);
        }

        void writePresent(const GSPresentationRequest &r)
        {
            // Registers only (the request also holds frame structs; those are derivable from the stream).
            const uint64_t v[8] = {r.pmode, r.smode2, r.dispfb1, r.display1, r.dispfb2, r.display2, r.bgcolor,
                                   r.vsyncTick};
            writeRecord(RecPresent, v, sizeof(v));
        }

        void countPrimitive(const GSPrimitiveBatch &batch)
        {
            const GSDrawState &s = batch.state;
            const GSContext &c = s.context;
            const uint32_t type = static_cast<uint32_t>(s.prim.type) & 7u;
            ++m_cur.prims[type];
            ++m_totalPrims;
            if (s.prim.tme)
                ++m_cur.textured;
            if (s.prim.abe)
                ++m_cur.blended;

            ++m_frameTargets[std::make_tuple(c.frame.fbp, c.frame.fbw, static_cast<uint32_t>(c.frame.psm),
                                             c.frame.fbmsk)];
            m_fbpBlocks.insert(c.frame.fbp * 32u);
            // TEST: ZTE bit 16, ZTST bits 17-18. Depth written unless ZMSK.
            const uint32_t zte = static_cast<uint32_t>((c.test >> 16) & 1u);
            const uint32_t ztst = static_cast<uint32_t>((c.test >> 17) & 3u);
            ++m_depth[std::make_tuple(c.zbuf.zbp, static_cast<uint32_t>(c.zbuf.psm),
                                      static_cast<uint32_t>(c.zbuf.zmask), zte, ztst)];
            ++m_tests[c.test];
            if (s.prim.abe)
                ++m_alphas[c.alpha];
            ++m_flags[std::make_tuple(static_cast<uint32_t>(s.prim.iip), static_cast<uint32_t>(s.prim.tme),
                                      static_cast<uint32_t>(s.prim.fge), static_cast<uint32_t>(s.prim.abe),
                                      static_cast<uint32_t>(s.prim.aa1), static_cast<uint32_t>(s.prim.fst),
                                      static_cast<uint32_t>(s.prim.ctxt))];
            ++m_misc[std::make_tuple(static_cast<uint32_t>(s.pabe), s.dthe, s.colclamp, c.fba, s.scanmsk)];
            if (s.prim.tme)
            {
                const GSTex0Reg &t = c.tex0;
                ++m_textures[std::make_tuple(t.tbp0, static_cast<uint32_t>(t.tbw), static_cast<uint32_t>(t.psm),
                                             static_cast<uint32_t>(t.tw), static_cast<uint32_t>(t.th),
                                             static_cast<uint32_t>(t.cpsm), static_cast<uint32_t>(t.tfx),
                                             static_cast<uint32_t>(t.tcc))];
                ++m_tex1[c.tex1];
                ++m_clamp[c.clamp];
            }

            // Bounding-box area, in the vertex units the front end hands over (checked against the samples below).
            if (batch.vertexCount >= 2)
            {
                float minX = batch.vertices[0].x, maxX = minX, minY = batch.vertices[0].y, maxY = minY;
                for (uint32_t i = 1; i < batch.vertexCount; ++i)
                {
                    minX = std::min(minX, batch.vertices[i].x);
                    maxX = std::max(maxX, batch.vertices[i].x);
                    minY = std::min(minY, batch.vertices[i].y);
                    maxY = std::max(maxY, batch.vertices[i].y);
                }
                m_bboxArea += static_cast<double>(maxX - minX) * static_cast<double>(maxY - minY);
                if (m_sampleVerts.size() < 24)
                {
                    char line[256];
                    std::snprintf(line, sizeof(line),
                                  "type %u n %u  v0 (%.2f, %.2f, z %.0f, s %.4f t %.4f q %.4f u %u v %u)  "
                                  "v1 (%.2f, %.2f)  ofx %u ofy %u  fst %u",
                                  type, batch.vertexCount, batch.vertices[0].x, batch.vertices[0].y,
                                  batch.vertices[0].z, batch.vertices[0].s, batch.vertices[0].t, batch.vertices[0].q,
                                  batch.vertices[0].u, batch.vertices[0].v, batch.vertices[1].x,
                                  batch.vertices[1].y, c.xyoffset.ofx, c.xyoffset.ofy,
                                  static_cast<uint32_t>(s.prim.fst));
                    m_sampleVerts.emplace_back(line);
                }
            }
        }

        void finish()
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            finishUnlocked();
        }

        void finishUnlocked()
        {
            if (m_done)
                return;
            m_done = true;
            m_recording = false;
            {
                std::lock_guard<std::recursive_mutex> fileLock(m_fileMutex);
                if (m_file)
                {
                    std::fclose(m_file);
                    m_file = nullptr;
                }
            }
            writeStats();
            std::cerr << "[tc3] gs capture: wrote " << m_framesDone.size() << " frames" << std::endl;
        }

        void writeStats()
        {
            FILE *f = std::fopen("..\\..\\logs\\gs_stats.txt", "w");
            if (!f)
                return;
            static const char *kTypes[8] = {"point", "line", "lstrip", "tri", "tstrip", "tfan", "sprite", "res7"};
            std::fprintf(f, "frames %zu, primitives %llu, mean bbox area %.1f px^2 (vertex units as recorded)\n\n",
                         m_framesDone.size(), static_cast<unsigned long long>(m_totalPrims),
                         m_totalPrims ? m_bboxArea / static_cast<double>(m_totalPrims) : 0.0);

            std::fprintf(f, "per frame: point line lstrip tri tstrip tfan sprite | textured blended | transfers "
                            "uploadKB cluts clears writeVram flush texflush | pmode smode2 dispfb1 display1 dispfb2 "
                            "display2 | presented WxH fbp\n");
            for (size_t i = 0; i < m_framesDone.size(); ++i)
            {
                const StatsFrame &s = m_framesDone[i];
                std::fprintf(f,
                             "%3zu: %u %u %u %u %u %u %u | %u %u | %u %.1f %u %u %u %u %u | %llx %llx %llx %llx "
                             "%llx %llx | %ux%u %x\n",
                             i, s.prims[0], s.prims[1], s.prims[2], s.prims[3], s.prims[4], s.prims[5], s.prims[6],
                             s.textured, s.blended, s.transfers, s.uploadBytes / 1024.0, s.cluts, s.clears,
                             s.writeVram, s.flushes, s.textureFlushes, static_cast<unsigned long long>(s.pmode),
                             static_cast<unsigned long long>(s.smode2), static_cast<unsigned long long>(s.dispfb1),
                             static_cast<unsigned long long>(s.display1), static_cast<unsigned long long>(s.dispfb2),
                             static_cast<unsigned long long>(s.display2), s.presentedW, s.presentedH,
                             s.presentedFbp);
            }

            std::fprintf(f, "\nframebuffers drawn to (FRAME fbp pages, fbw, psm, fbmsk): prims\n");
            for (const auto &[k, n] : m_frameTargets)
                std::fprintf(f, "  fbp %03x (block %05x) fbw %u psm %02x fbmsk %08x: %llu\n", std::get<0>(k),
                             std::get<0>(k) * 32u, std::get<1>(k), std::get<2>(k), std::get<3>(k),
                             static_cast<unsigned long long>(n));

            std::fprintf(f, "\ndepth (zbp pages, psm, zmsk, zte, ztst): prims\n");
            for (const auto &[k, n] : m_depth)
                std::fprintf(f, "  zbp %03x psm %02x zmsk %u zte %u ztst %u: %llu\n", std::get<0>(k), std::get<1>(k),
                             std::get<2>(k), std::get<3>(k), std::get<4>(k), static_cast<unsigned long long>(n));

            std::fprintf(f, "\ntextures (tbp0 blocks, tbw, psm, tw, th, cpsm, tfx, tcc): prims  [RT = tbp0 is a "
                            "framebuffer drawn this capture]\n");
            for (const auto &[k, n] : m_textures)
                std::fprintf(f, "  tbp0 %05x tbw %u psm %02x %ux%u cpsm %02x tfx %u tcc %u: %llu%s\n",
                             std::get<0>(k), std::get<1>(k), std::get<2>(k), 1u << std::get<3>(k),
                             1u << std::get<4>(k), std::get<5>(k), std::get<6>(k), std::get<7>(k),
                             static_cast<unsigned long long>(n), m_fbpBlocks.count(std::get<0>(k)) ? "  RT" : "");

            std::fprintf(f, "\nALPHA (blend) values on blended prims: count  [A B C D: 0 Cs 1 Cd 2 0; C: 0 As 1 Ad 2 "
                            "FIX]\n");
            for (const auto &[k, n] : m_alphas)
                std::fprintf(f, "  %016llx  A%u B%u C%u D%u FIX %u: %llu\n", static_cast<unsigned long long>(k),
                             static_cast<unsigned>(k & 3u), static_cast<unsigned>((k >> 2) & 3u),
                             static_cast<unsigned>((k >> 4) & 3u), static_cast<unsigned>((k >> 6) & 3u),
                             static_cast<unsigned>((k >> 32) & 0xFFu), static_cast<unsigned long long>(n));

            std::fprintf(f, "\nTEST values: count  [ATE 0, ATST 1-3, AREF 4-11, AFAIL 12-13, DATE 14, DATM 15, ZTE 16, "
                            "ZTST 17-18]\n");
            for (const auto &[k, n] : m_tests)
                std::fprintf(f, "  %016llx: %llu\n", static_cast<unsigned long long>(k),
                             static_cast<unsigned long long>(n));

            std::fprintf(f, "\nTEX1 values (textured prims): count  [MMAG bit 5, MMIN 6-8, MXL 2-4, LCM 0, K 32+]\n");
            for (const auto &[k, n] : m_tex1)
                std::fprintf(f, "  %016llx: %llu\n", static_cast<unsigned long long>(k),
                             static_cast<unsigned long long>(n));

            std::fprintf(f, "\nCLAMP values (textured prims): count\n");
            for (const auto &[k, n] : m_clamp)
                std::fprintf(f, "  %016llx: %llu\n", static_cast<unsigned long long>(k),
                             static_cast<unsigned long long>(n));

            std::fprintf(f, "\nPRIM flags (iip tme fge abe aa1 fst ctxt): prims\n");
            for (const auto &[k, n] : m_flags)
                std::fprintf(f, "  %u %u %u %u %u %u %u: %llu\n", std::get<0>(k), std::get<1>(k), std::get<2>(k),
                             std::get<3>(k), std::get<4>(k), std::get<5>(k), std::get<6>(k),
                             static_cast<unsigned long long>(n));

            std::fprintf(f, "\nmisc (pabe dthe colclamp fba scanmsk): prims\n");
            for (const auto &[k, n] : m_misc)
                std::fprintf(f, "  %u %llx %llx %llx %llx: %llu\n", std::get<0>(k),
                             static_cast<unsigned long long>(std::get<1>(k)),
                             static_cast<unsigned long long>(std::get<2>(k)),
                             static_cast<unsigned long long>(std::get<3>(k)),
                             static_cast<unsigned long long>(std::get<4>(k)), static_cast<unsigned long long>(n));

            std::fprintf(f, "\ntransfers (dir dbp dbw dpsm w h): count  [dir 0 host->local, 1 local->host, 2 "
                            "local->local]\n");
            for (const auto &[k, n] : m_transfers)
                std::fprintf(f, "  %u %05x %u %02x %ux%u: %llu\n", std::get<0>(k), std::get<1>(k), std::get<2>(k),
                             std::get<3>(k), std::get<4>(k), std::get<5>(k), static_cast<unsigned long long>(n));
            std::fprintf(f, "local->host bytes read back: %llu\n", static_cast<unsigned long long>(m_localToHostBytes));

            std::fprintf(f, "\nsample primitives:\n");
            for (const auto &line : m_sampleVerts)
                std::fprintf(f, "  %s\n", line.c_str());
            std::fclose(f);
        }

        std::unique_ptr<GSCpuBackend> m_inner;
        double m_startSeconds;
        uint32_t m_frames;
        std::chrono::steady_clock::time_point m_t0;

        std::mutex m_mutex;
        std::recursive_mutex m_fileMutex;
        FILE *m_file = nullptr;
        bool m_recording = false;
        bool m_done = false;

        StatsFrame m_cur{};
        std::vector<StatsFrame> m_framesDone;
        uint64_t m_totalPrims = 0;
        double m_bboxArea = 0.0;
        uint64_t m_localToHostBytes = 0;
        std::set<uint32_t> m_fbpBlocks;
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, uint64_t> m_frameTargets;
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, uint64_t> m_depth;
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, uint64_t>
            m_textures;
        std::map<uint64_t, uint64_t> m_alphas, m_tests, m_tex1, m_clamp;
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, uint64_t> m_flags;
        std::map<std::tuple<uint32_t, uint64_t, uint64_t, uint64_t, uint64_t>, uint64_t> m_misc;
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, uint64_t> m_transfers;
        std::vector<std::string> m_sampleVerts;
    };
}

// Called from applyTc3Overrides (tc3_overrides.cpp).
void tc3InstallGsCapture(PS2Runtime &runtime)
{
    const char *env = std::getenv("TC3_GS_CAPTURE");
    if (!env || !*env)
        return;
    double start = 0.0;
    unsigned frames = 0;
    if (std::sscanf(env, "%lf,%u", &start, &frames) != 2 || frames == 0u)
    {
        std::cerr << "[tc3] gs capture: TC3_GS_CAPTURE wants \"start_seconds,frames\"" << std::endl;
        return;
    }
    runtime.gs().setRasterBackend(std::make_unique<CaptureBackend>(start, frames));
    std::cerr << "[tc3] gs capture armed: start " << start << " s, " << frames << " frames" << std::endl;
}
