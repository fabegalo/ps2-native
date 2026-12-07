#include "emulator/imports/iop_cdvd.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/imports/iop_intrman.h"
#include "emulator/imports/iop_ioman.h"
#include "emulator/services/iop_rpc.h"
#include "ps2x/iop/iop_host.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <vector>

using namespace ps2x::iop;
using namespace ps2x::iop::detail;

class ImageHost final : public IopHost {
public:
    std::vector<uint8_t> image = std::vector<uint8_t>(26u * 2048u);
    IopDiscMedia media{0, 0x14, false};
    unsigned opens = 0, closes = 0;
    uint64_t sizeOverride = 0;
    IopDiscMedia discMedia() const override { return media; }
    bool readGuest(uint32_t, void*, size_t) const override { return false; }
    bool writeGuest(uint32_t, const void*, size_t) override { return false; }
    bool zeroGuest(uint32_t, size_t) override { return false; }
    bool normalizeGuestAddress(uint32_t, uint32_t&) const override { return false; }
    uint32_t allocateIopHandle(IopHandleKind) override { return 1; }
    uint32_t allocateGuest(uint32_t, uint32_t) override { return 0; }
    void freeGuest(uint32_t) override {}
    void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
    std::string hostPath(HostPathKind kind) const override { return kind == HostPathKind::CdImage ? "fixture.iso" : ""; }
    std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
    uint64_t openHostFile(std::string_view) override { ++opens; return 1; }
    bool hostFileSize(uint64_t, uint64_t& size) const override { size=sizeOverride ? sizeOverride : image.size(); return true; }
    bool readHostFile(uint64_t, uint64_t offset, void* data, size_t size, size_t& read) override {
        read=0;
        if (offset > image.size() || size > image.size()-offset) return false;
        std::memcpy(data,image.data()+offset,size); read=size; return true;
    }
    void closeHostFile(uint64_t) override { ++closes; }
    int32_t memoryCard(const MemoryCardRequest&) override { return -1; }
    bool hasGuestFunction(uint32_t) const override { return false; }
    bool invokeGuestFunction(uint64_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t*) override { return false; }
    void log(LogLevel,std::string_view) override {}
    void word(size_t offset, uint32_t value) { std::memcpy(image.data()+offset,&value,4); }
};

int main() {
    ImageHost host;
    IopMemory memory;
    memory.attachHost(&host);
    IopKernel kernel(memory);
    IopCdvd cdvd(host,memory,kernel);
    IopCpuState ready{};
    ready.gpr[4] = 1;
    if (!cdvd.dispatchImport(4, ready)) return 1;
    ready.gpr[4] = static_cast<uint32_t>(-11);
    if (!cdvd.dispatchImport(50, ready)) return 1;
    const auto readyEvent = ready.gpr[2];
    ready.gpr[4] = readyEvent; ready.gpr[5] = ~4u;
    if (!kernel.dispatchEventImport(8, ready) || kernel.eventFlagReady(readyEvent, 4, 0)) return 1;
    cdvd.serviceReady();
    if (!kernel.eventFlagReady(readyEvent, 4, 0)) {
        std::cerr << "Native CDVDFSV readiness wait was never signaled\n"; return 1;
    }
    ready.gpr[4] = static_cast<uint32_t>(-3);
    if (!cdvd.dispatchImport(50, ready) || ready.gpr[2]) return 1;
    for (const auto [mode, accepted] : {std::pair{0u, 1u}, {1u, 0u}, {2u, 1u}, {0xffu, 1u}}) {
        ready.gpr[4] = mode;
        if (!cdvd.dispatchImport(75, ready)) return 1;
        ready.gpr[4] = static_cast<uint32_t>(-12);
        if (!cdvd.dispatchImport(50, ready) || ready.gpr[2] != accepted) {
            std::cerr << "Native DiskReady2 media-mode query disagrees with the mounted DVD\n"; return 1;
        }
    }
    ready.gpr[4] = 0;
    if (!cdvd.dispatchImport(75, ready)) return 1;
    if (memory.read8(0x1f402005u) != 0x40 || ((memory.read32(0x1f402004u) >> 8u) & 0xffu) != 0x40) return 1;
    if (memory.read8(0x1f40200fu) != 0x14 || (memory.read32(0x1f40200cu) >> 24u) != 0x14) return 1;
    IopCpuState tray{};
    tray.gpr[4]=2; tray.gpr[5]=0x1200;
    memory.write32(0x1200,0xdeadbeefu);
    if (!cdvd.dispatchImport(14,tray) || tray.gpr[2]!=1 || memory.read32(0x1200)!=0) {
        std::cerr << "CDVD tray change check did not use the mounted device\n"; return 1;
    }
    for (uint8_t status : {uint8_t(1), uint8_t(0)}) {
        host.media.trayOpen = status != 0;
        for (uint32_t expected : {1u,0u}) {
            if (!cdvd.dispatchImport(14,tray) || tray.gpr[2]!=1 || memory.read32(0x1200)!=expected) {
                std::cerr << "CDVD tray change was lost or reported twice\n"; return 1;
            }
        }
    }
    host.media.trayOpen = true;
    tray.gpr[5]=0x1ffffeu;
    if (!cdvd.dispatchImport(14,tray) || tray.gpr[2]!=0) return 1;
    tray.gpr[5]=0x1200;
    if (!cdvd.dispatchImport(14,tray) || tray.gpr[2]!=1 || memory.read32(0x1200)!=1) return 1;
    cdvd.reset();
    if (!cdvd.dispatchImport(14,tray) || tray.gpr[2]!=1 || memory.read32(0x1200)!=1) return 1;
    for (uint32_t mode : {0u,1u,3u}) {
        tray.gpr[4]=mode; tray.gpr[5]=0x1200;
        memory.write32(0x1200,0xdeadbeefu);
        if (cdvd.dispatchImport(14,tray) || memory.read32(0x1200)!=0xdeadbeefu) return 1;
    }
    host.media.trayOpen = false;
    const size_t pvd=16*2048;
    host.image[pvd]=1; host.image[pvd+6]=1;
    std::memcpy(host.image.data()+pvd+1,"CD001",5);
    host.image[pvd+156]=34;
    host.word(pvd+158,20); host.word(pvd+166,2048);
    const size_t entry=20*2048;
    host.image[entry]=44; host.image[entry+32]=10;
    host.word(entry+2,24); host.word(entry+10,13);
    std::memcpy(host.image.data()+entry+33,"TEST.BIN;1",10);
    const char path[]="cdrom0:\\test.bin;1";
    (void)memory.writeRam(0x1000,path,sizeof(path));
    IopCpuState cpu{};
    cpu.gpr[4]=0x1100; cpu.gpr[5]=0x1000;
    if (!cdvd.dispatchImport(10,cpu) || cpu.gpr[2]!=1 ||
        memory.read32(0x1100)!=24 || memory.read32(0x1104)!=13) {
        std::cerr << "IOP lookup did not use original ISO directory\n"; return 1;
    }
    host.word(24*2048,0x53494621u);
    const std::array<uint8_t,2048> destination{};
    (void)memory.writeRam(0x2000,destination.data(),destination.size());
    cpu.gpr[4]=memory.read32(0x1100); cpu.gpr[5]=1; cpu.gpr[6]=0x2000;
    if (!cdvd.dispatchImport(6,cpu) || cpu.gpr[2]!=1 || memory.read32(0x2000)!=0x53494621u) {
        std::cerr << "IOP search and sector read disagree\n"; return 1;
    }
    const std::string cnf = "BOOT2 = cdrom0:\\TEST_123.45;1\r\nVER = 1.00\r\n";
    const auto file = [&](size_t at, std::string_view name, uint32_t lsn, uint32_t size) {
        host.image[at] = static_cast<uint8_t>((33u + name.size() + 1u) & ~1u);
        host.image[at+32] = static_cast<uint8_t>(name.size());
        host.word(at+2, lsn); host.word(at+10, size);
        std::memcpy(host.image.data()+at+33, name.data(), name.size());
    };
    file(entry+44, "SYSTEM.CNF;1", 21, static_cast<uint32_t>(cnf.size()));
    file(entry+90, "TEST_123.45;1", 22, 4);
    std::memcpy(host.image.data()+21*2048, cnf.data(), cnf.size());
    IopCpuState key{};
    key.gpr[6] = 75; key.gpr[7] = 0x1300;
    const std::array<uint8_t,16> expectedKey{0x0c,0xea,0xb4,0x48,0xcd,0,0,0,0,0,0,0,0,0,0x0c,5};
    std::array<uint8_t,16> actualKey{};
    (void)memory.writeRam(0x1300, actualKey.data(), actualKey.size());
    if (!cdvd.dispatchImport(35,key) || key.gpr[2]!=1 ||
        !memory.readRam(0x1300,actualKey.data(),actualKey.size()) || actualKey!=expectedKey) {
        std::cerr << "ReadKey did not identify the original ISO boot executable\n"; return 1;
    }
    key.gpr[6] = 3075;
    auto alternateKey = expectedKey; alternateKey[14] = 0; alternateKey[15] = 1;
    if (!cdvd.dispatchImport(35,key) || key.gpr[2]!=1 ||
        !memory.readRam(0x1300,actualKey.data(),actualKey.size()) || actualKey!=alternateKey) return 1;
    key.gpr[6] = 75;
    if (!cdvd.dispatchImport(35,key) || key.gpr[2]!=1) return 1;
    host.media.trayOpen = true; ++host.media.generation;
    if (!cdvd.dispatchImport(35,key) || key.gpr[2] ||
        !memory.readRam(0x1300,actualKey.data(),actualKey.size()) || actualKey!=expectedKey) return 1;
    host.media.trayOpen = false; ++host.media.generation;
    host.image[21*2048] = 'X';
    if (!cdvd.dispatchImport(35,key) || key.gpr[2] ||
        !memory.readRam(0x1300,actualKey.data(),actualKey.size()) || actualKey!=expectedKey) return 1;
    host.image[21*2048] = 'B';
    key.gpr[6] = 4246;
    bool unsupportedKey = false;
    try { (void)cdvd.dispatchImport(35,key); } catch (const std::runtime_error&) { unsupportedKey = true; }
    if (!unsupportedKey) return 1;
    const auto opened = host.opens, closed = host.closes;
    ++host.media.generation;
    host.word(24*2048, 0x12345678u);
    if (memory.read8(0x1f40200bu) != 1) return 1;
    if (!cdvd.dispatchImport(6,cpu) || cpu.gpr[2]!=1 || memory.read32(0x2000)!=0x12345678u ||
        host.opens <= opened || host.closes <= closed) return 1;
    tray.gpr[4]=2;
    if (!cdvd.dispatchImport(14,tray) || memory.read32(0x1200)!=1 ||
        !cdvd.dispatchImport(14,tray) || memory.read32(0x1200)!=0) return 1;
    if (memory.read8(0x1f40200bu) != 0) return 1;
    host.media.type = 0;
    ++host.media.generation;
    if (!cdvd.dispatchImport(12,tray) || tray.gpr[2]!=0 ||
        !cdvd.dispatchImport(6,cpu) || cpu.gpr[2]!=0) return 1;
    if (memory.read8(0x1f40200fu) || memory.read8(0x1f40200au)) return 1;
    if (!cdvd.dispatchImport(13,tray) || tray.gpr[2]!=2) return 1;
    host.media.type = 0x12;
    ++host.media.generation;
    if (!cdvd.dispatchImport(12,tray) || tray.gpr[2]!=0x12) return 1;
    const auto readCommand = [&](uint32_t lsn, uint32_t sectors, uint8_t command = 6) {
        std::array<uint8_t,11> parameters{};
        std::memcpy(parameters.data(), &lsn, 4);
        std::memcpy(parameters.data()+4, &sectors, 4);
        parameters[9]=3;
        for (const auto byte : parameters) memory.write8(0x1f402005u,byte);
        memory.write8(0x1f402004u,command);
    };
    const auto sectorEvent = [&](bool delayed) {
        const auto event=memory.takeDmaStart();
        if (!event || event->irq!=IopMemory::CdvdReadEvent || (event->delayCycles!=0)!=delayed) return false;
        memory.serviceCdvdRead(); return true;
    };
    const auto acknowledge = [&] {
        bool dma=false,cd=false;
        for (unsigned n=0; n<4; ++n) {
            const auto event=memory.takeDmaStart();
            if (!event) break;
            if (event->irq==0x23) dma=memory.completeSio2Dma(event->irq);
            else if (event->irq==2) cd=true;
            else return false;
        }
        const bool ready=memory.read8(0x1f402005u)==0x40 && memory.read8(0x1f402008u)==1;
        memory.write8(0x1f402008u,1);
        memory.write32(0x1f8010f4u,memory.read32(0x1f8010f4u)|(1u<<27u));
        return dma && cd && ready && !memory.read8(0x1f402008u) &&
            !(memory.read32(0x1f8010f4u)&(1u<<27u));
    };
    struct NoGuest final : IopGuestExecutor {
        uint32_t executeGuestFunction(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t) override {
            throw std::runtime_error("Enabling DMA must not invoke a guest callback");
        }
    } executor;
    {
        IopMemory driverMemory;
        IopIoman ioman(driverMemory);
        driverMemory.write32(0x1000,0x1100); driverMemory.write32(0x1010,0x1200);
        if (!driverMemory.writeRam(0x1100,"fixture",8) ||
            !driverMemory.writeRam(0x1300,"fixture0:/data",15)) return 1;
        driverMemory.write32(0x120c,0x1800); // open
        driverMemory.write32(0x1210,0x1840); // close
        driverMemory.write32(0x1214,0x1880); // read
        IopCpuState add{}; add.gpr[4]=0x1000; add.gpr[28]=0x2222;
        if (!ioman.dispatchImport(20,add,executor) || add.gpr[2]) return 1;
        const auto open = [&](IopCpuState& call, int id, uint32_t ra, uint32_t gp) {
            call.pc=0x1500; call.gpr[31]=ra; call.gpr[28]=gp;
            call.gpr[29]=0x2000; call.gpr[4]=0x1300; call.gpr[5]=1;
            return ioman.dispatchImport(4,call,executor,id) && call.pc==0x1800 &&
                call.gpr[31]==IopIoman::DriverReturn && call.gpr[28]==0x2222 && call.gpr[29]==0x2000;
        };
        IopCpuState first{},second{};
        if (!open(first,11,0x1510,0xaaaa) || !open(second,12,0x1520,0xbbbb)) {
            std::cerr << "IOMAN did not hand the driver to its calling thread\n"; return 1;
        }
        const auto file=first.gpr[4], other=second.gpr[4];
        first.yielded=true;
        if (file==other || ioman.completeDriverCall(first,11) || driverMemory.read32(file+8)!=0x1000) return 1;
        second.pc=IopIoman::DriverReturn; second.gpr[2]=uint32_t(-2);
        if (!ioman.completeDriverCall(second,12) || int32_t(second.gpr[2])!=-2 ||
            driverMemory.read32(other+8) || second.pc!=0x1520 || second.gpr[28]!=0xbbbb) return 1;
        first.yielded=false; first.pc=IopIoman::DriverReturn; first.gpr[2]=0;
        if (!ioman.completeDriverCall(first,11) || first.gpr[2]!=0 || first.pc!=0x1510 || first.gpr[28]!=0xaaaa) return 1;
        for (auto* call : {&first,&second}) {
            call->pc=0x1500; call->gpr[4]=0; call->gpr[5]=0x1900; call->gpr[6]=32;
            if (!ioman.dispatchImport(6,*call,executor,call==&first?11:12) || call->pc!=0x1880 ||
                call->gpr[4]!=file || call->gpr[5]!=0x1900 || call->gpr[6]!=32) return 1;
        }
        second.pc=IopIoman::DriverReturn; second.gpr[2]=8;
        first.pc=IopIoman::DriverReturn; first.gpr[2]=16;
        if (!ioman.completeDriverCall(second,12) || second.gpr[2]!=8 || second.gpr[28]!=0xbbbb ||
            !ioman.completeDriverCall(first,11) || first.gpr[2]!=16 || first.gpr[28]!=0xaaaa) return 1;
        first.pc=0x1500; first.gpr[4]=0;
        if (!ioman.dispatchImport(5,first,executor,11) || first.pc!=0x1840) return 1;
        first.pc=IopIoman::DriverReturn; first.gpr[2]=7;
        if (!ioman.completeDriverCall(first,11) || first.gpr[2] || driverMemory.read32(file+8) ||
            ioman.completeDriverCall(first,11)) return 1;
    }
    IopIntrman intrman(memory);
    IopCpuState irq{}; irq.gpr[4]=0x23;
    if (!intrman.dispatchImport(6,irq,executor) ||
        (memory.read32(0x1f8010f4u)&((1u<<19u)|(1u<<23u)))!=((1u<<19u)|(1u<<23u))) {
        std::cerr << "EnableIntr did not enable the primary DMA3 interrupt\n"; return 1;
    }
    memory.write32(0x4000,0xdeadbeefu);
    memory.write32(0x1f8010b0u,0x4000);
    memory.write32(0x1f8010b4u,(32u<<16u)|32u);
    memory.write32(0x1f8010b8u,0x01000200u);
    readCommand(24,2);
    if (memory.read8(0x1f402005u)!=0x80 || memory.read8(0x1f40200au)!=6 ||
        memory.read32(0x4000)!=0xdeadbeefu || !sectorEvent(true) ||
        memory.read32(0x4000)!=0x12345678u || !(memory.read32(0x1f8010b8u)&0x01000000u) ||
        !sectorEvent(true) || memory.read32(0x1f8010b0u)!=0x5000 ||
        memory.read32(0x1f8010b4u)!=32u || (memory.read32(0x1f8010b8u)&0x01000000u) ||
        !(memory.read32(0x1f8010f4u)&(1u<<27u)) || !acknowledge()) {
        std::cerr << "CDVD DMA3 did not deliver sectors and complete through both interrupts"
            << std::hex << " ready=" << unsigned(memory.read8(0x1f402005u))
            << " error=" << unsigned(memory.read8(0x1f402006u))
            << " madr=" << memory.read32(0x1f8010b0u) << " bcr=" << memory.read32(0x1f8010b4u)
            << " chcr=" << memory.read32(0x1f8010b8u) << " data=" << memory.read32(0x4000) << '\n'; return 1;
    }
    // Sector availability may precede DMA; a short DMA completes without completing the read.
    readCommand(24,1);
    if (!sectorEvent(true) || memory.hasDmaStart() || memory.read8(0x1f402005u)!=0x80) return 1;
    memory.write32(0x1f8010b0u,0x6000);
    memory.write32(0x1f8010b4u,(1u<<16u)|32u);
    memory.write32(0x1f8010b8u,0x01000200u);
    if (!sectorEvent(false) || memory.read8(0x1f402008u) || memory.read8(0x1f402005u)!=0x80) return 1;
    const auto shortDma=memory.takeDmaStart();
    if (!shortDma || shortDma->irq!=0x23 || !memory.completeSio2Dma(shortDma->irq)) return 1;
    memory.write32(0x1f8010b4u,(1u<<16u)|512u);
    memory.write32(0x1f8010b8u,0x01000200u);
    if (!sectorEvent(false) || memory.read32(0x6000)!=0x12345678u || !acknowledge()) return 1;
    memory.write32(0x7000,0xdeadbeefu);
    memory.write32(0x1f8010b0u,0x7000);
    memory.write32(0x1f8010b4u,(1u<<16u)|512u);
    memory.write32(0x1f8010b8u,0x01000200u);
    readCommand(24,1);
    host.media.trayOpen=true; ++host.media.generation;
    if (!sectorEvent(true) || memory.read32(0x7000)!=0xdeadbeefu ||
        memory.read8(0x1f402005u)!=0x41 || memory.read8(0x1f402006u)!=0x11 ||
        memory.read8(0x1f402006u)!=0) return 1;
    const auto absent=memory.takeDmaStart();
    if (!absent || absent->irq!=2) return 1;
    memory.write8(0x1f402008u,1);
    host.media.trayOpen=false; ++host.media.generation;
    memory.write32(0x1f8010b8u,0);
    cpu.gpr[4]=0x1100; cpu.gpr[5]=0x1000;
    // A malformed ISO directory must fail without publishing a partial result.
    const uint32_t untouched=0xAABBCCDD;
    memory.write32(0x1100,untouched); host.image[entry]=33;
    if (!cdvd.dispatchImport(10,cpu) || cpu.gpr[2]!=0 || memory.read32(0x1100)!=untouched) return 1;
    host.image[entry]=44; host.image[pvd+1]='X';
    if (!cdvd.dispatchImport(10,cpu) || cpu.gpr[2]!=0 || memory.read32(0x1100)!=untouched) return 1;
    readCommand(24,1);
    memory.reset(); cdvd.reset();
    if (memory.read8(0x1f402005u)!=0x40 || memory.read8(0x1f402008u) || memory.hasDmaStart()) return 1;
    host.media.type=0x14; ++host.media.generation;
    irq.gpr[4]=0x23;
    if (!intrman.dispatchImport(6,irq,executor)) return 1;
    memory.write32(0x1f8010b0u,0x8000);
    memory.write32(0x1f8010b4u,(4u<<16u)|129u);
    memory.write32(0x1f8010b8u,0x01000200u);
    readCommand(24,1,8);
    std::array<uint8_t,2064> dvd{};
    // Independent polynomial-division vector: ID 00030018, 78563412 then zero payload.
    const std::array<uint8_t,12> dvdHeader{0,3,0,24,0x39,0x22,0,0,0,0,0,0};
    const std::array<uint8_t,4> dvdEdc{0xdd,0x77,0x34,0xa6};
    if (!sectorEvent(true) || !memory.readRam(0x8000,dvd.data(),dvd.size()) ||
        !std::equal(dvdHeader.begin(),dvdHeader.end(),dvd.begin()) ||
        !std::equal(dvdEdc.begin(),dvdEdc.end(),dvd.begin()+2060) ||
        !std::equal(host.image.begin()+24*2048,host.image.begin()+25*2048,dvd.begin()+12) ||
        memory.read32(0x1f8010b0u)!=0x8810 || memory.read32(0x1f8010b4u)!=129u || !acknowledge()) {
        std::cerr << "DVD DMA3 frame, checksums or completion mismatch\n"; return 1;
    }
    for (uint64_t size : {uint64_t(2298497)*2048, uint64_t(26)*2048+1}) {
        host.sizeOverride=size;
        bool rejected=false;
        try { (void)cdvd.readHardwareSector(24,dvd.data(),dvd.size()); }
        catch (const std::runtime_error&) { rejected=true; }
        if (!rejected) { std::cerr << "Unverified DVD geometry was fabricated\n"; return 1; }
    }
    host.sizeOverride=0;
    host.media.type=0x12; ++host.media.generation;
    readCommand(24,1,8);
    if (memory.read8(0x1f402005u)!=0x41 || memory.read8(0x1f402006u)!=0x14) return 1;
    std::cout << "PASS tray checks, original ISO lookup and malformed directory rejection\n";
}
