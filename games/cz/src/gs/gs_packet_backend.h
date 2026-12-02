#pragma once
#include "runtime/gs/gs_backend.h"
#include "../rhi/gs_runtime_session.h"
#include <memory>
namespace tc3::gs {
struct PacketProfile {
    uint32_t width=0,height=0,shadowStride=2;
    std::vector<GSFrameReg> banks;
    std::vector<GSZbufReg> depths;
};
// Independent memory/CLUT/packet producer. The visible validation backend separately owns the CPU oracle.
class PacketBackend final : public GSRasterBackend {
public:
    explicit PacketBackend(PacketProfile profile);~PacketBackend();
    void Initialize(uint8_t*,uint32_t) override;void Reset() override;void Submit(const GSPrimitiveBatch&) override;
    void LoadClut(const GSTex0Reg&,const GSTexClutReg&) override;
    void BeginTransfer(const GSTransferCommand&) override;void UploadImage(const uint8_t*,uint32_t) override;
    void Flush() override;void TextureFlush() override;void Sync(GSSyncReason) override;
    PresentationFrame Present(const GSPresentationRequest&) override;
    bool ClearFramebuffer(const GSContext&,uint32_t) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t*,uint32_t) override;
    uint32_t ReadVram(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t) const override;
    void WriteVram(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t) override;
    void SnapshotVram(std::vector<uint8_t>&) const override;GSTransferSnapshot GetTransferSnapshot() const override;
    rhi::GsRuntimeConfig RuntimeConfig(const std::string& shaders) const;
    void Reconfigure(PacketProfile profile);
    void Finish(rhi::GsFramePacket& packet);
    bool NeedsDrain() const;
    const std::vector<uint32_t>& Atlas() const;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
