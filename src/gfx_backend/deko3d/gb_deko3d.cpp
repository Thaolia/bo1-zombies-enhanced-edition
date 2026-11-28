// The deko3d backend. Shaders are DKSH that uam compiled offline (no runtime GLSL compiler -- the GL path's OOM,
// docs/PORTING.md). This stage draws geometry: DKSH shaders bound as a pipeline (vertex attribute + blend + depth +
// raster state translated from the contract), vertex/index buffers, the two std140 constant blocks (vertex UBO at
// binding 0, pixel UBO at binding 1, docs/RENDERER.md), and a draw. Textures are bound to a single placeholder image
// for now (geometry and lighting render; per-material textures via descriptor sets are the next step), so the result
// shows shapes, not final colours. Passes clear the engine's real targets and Present blits the final image.

#include <switch.h>

#include <deko3d.h>

#include "../gb_backend.h"
#include "../gb_common.h"
#include "gb_deko3d.h"

#include "asr/asr_table.h" // Arm ASR's passes: their deko3d slots (tools/asr/make_asr_gl.py)
#include "asr_dksh.h"      // and their DKSH, which the build compiled (CMakeLists.txt, bo1_asr_dksh)
#include <host/ffxm_fsr2.h>

#include <malloc.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" void Switch_BootLogWrite(const char *text); // switch_main.cpp

namespace gb::deko3d
{
namespace
{
constexpr unsigned kFbCount = 2;
constexpr uint32_t kCmdMemSize = 16 << 20;  // a map frame records many draws
constexpr uint32_t kCodeChunk = 4 << 20;    // shader code pool grows in 4 MiB blocks
// Per-frame uniform memory, bump-allocated. Each draw whose constants changed takes a full 4112-byte block (D3D9's
// 256 registers + the fixup): 16 MiB held ~4 080 of them, and Call of the Dead's heavy frames needed ~1 300 more, drawn
// with another draw's constants. 48 MiB holds ~12 200.
constexpr uint32_t kUboRingSize = 48 << 20;
// Frames the GPU may still run while the next one is recorded. With one, the first draw of every frame waited for the
// previous frame's GPU work, so a frame cost its CPU recording plus its GPU time; with two they overlap. Each slot has
// its own command memory, fence, uniform ring and upload staging.
constexpr unsigned kFramesInFlight = 2;

DkDevice s_device;
DkQueue s_queue;
Caps s_caps;

std::vector<DkMemBlock> s_codeBlocks;
uint32_t s_codeOffset = 0;

void Log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    std::printf("[gb-deko3d] %s\n", line);
    std::fflush(stdout);
    // svcOutputDebugString reaches the emulator's own log immediately (it survives an abort that loses buffered SD
    // writes), which is how a message logged right before a deko3d assert can still be read.
    {
        char dbg[560];
        const int n = std::snprintf(dbg, sizeof(dbg), "[gb-deko3d] %s", line);
        svcOutputDebugString(dbg, n > 0 ? size_t(n) : 0);
    }
    // Also to the SD boot log, the only log a user's console run leaves: the emulator does not capture the guest's
    // stdout. Through the process's one boot-log writer, as a second fopen of the file fails on the console.
    {
        char sd[560];
        std::snprintf(sd, sizeof(sd), "[gb-deko3d] %s\n", line);
        Switch_BootLogWrite(sd);
    }
}

// The heap in use: deko3d allocates every memory block from it (no storage given), so this is the backend's footprint
// plus the engine's, the figure that runs out first on the console (switch-homebrew.md, mallinfo).
double HeapMB()
{
    const struct mallinfo mi = mallinfo();
    return double(static_cast<unsigned>(mi.uordblks)) / double(1 << 20);
}

// deko3d reports API misuse / resource problems here (only the debug build, libdeko3dd, validates); it is how a bad
// pipeline/vertex/descriptor state shows up instead of silently faulting the GPU.
void Log(const char *fmt, ...);
void DebugCallback(void *, const char *context, DkResult result, const char *message)
{
    Log("DEBUG %s (result %d): %s", context ? context : "?", int(result), message ? message : "");
}

uint32_t AlignUp(uint64_t value, uint64_t alignment)
{
    return uint32_t((value + alignment - 1) & ~(alignment - 1));
}

// Live memory blocks: each one is an nvmap handle and a GPU mapping that nvservices keeps in the small transfer memory
// libnx gives it, a limit the console has and Ryujinx does not emulate.
uint32_t s_blocksLive = 0;
uint64_t s_blockBytes = 0;

DkMemBlock MakeBlock(uint32_t size, uint32_t flags)
{
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, s_device, AlignUp(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    const DkMemBlock block = dkMemBlockCreate(&maker);
    if (block)
    {
        ++s_blocksLive;
        s_blockBytes += maker.size;
    }
    else
        Log("MakeBlock: dkMemBlockCreate failed (%u bytes, flags 0x%x) with %u blocks live (%.1f MB), heap %.1f MB",
            maker.size, flags, s_blocksLive, double(s_blockBytes) / double(1 << 20), HeapMB());
    return block;
}

void FreeBlock(DkMemBlock block)
{
    --s_blocksLive;
    s_blockBytes -= dkMemBlockGetSize(block);
    dkMemBlockDestroy(block);
}

// Textures and buffer stores take ranges of a few large blocks, not a block each. Every DkMemBlock is an nvmap handle
// and a GPU mapping in nvservices: the console refuses new ones past ~1330 live (dkMemBlockCreate fails, and the
// release library aborts), where Ryujinx has no limit and the main menu alone held 2860 (docs/PORTING.md). First fit
// over each chunk's coalesced free list, as deko3d's sample framework (CMemPool) does; a range too big to share gets
// a block of its own.
struct Pool;
struct Chunk
{
    Pool *pool = nullptr;
    DkMemBlock mem = nullptr;
    uint32_t live = 0;                 // ranges handed out
    std::map<uint32_t, uint32_t> free; // offset -> size, no two adjacent
};

struct Pool
{
    uint32_t flags;
    uint32_t chunkSize;
    std::vector<Chunk *> chunks;
};

struct Range
{
    DkMemBlock mem = nullptr;
    uint32_t offset = 0, size = 0;
    Chunk *chunk = nullptr; // null: the range owns `mem`
};

// Ryujinx's DMA copy into an image read-modify-writes a GOB-rounded range that can run past the image's end
// (switch-homebrew.md); past the end of a block that is an unmapped page and kills the emulator, so every block that
// holds images keeps this much unused at its end. Inside a chunk the overrun rewrites a neighbour's bytes with
// themselves.
constexpr uint32_t kImageTail = 64 << 10;

Pool s_imagePool = {DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, 64u << 20, {}};
Pool s_dataPool = {DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, 16u << 20, {}};

Range Allocate(Pool &pool, uint32_t size, uint32_t alignment)
{
    const uint32_t tail = (pool.flags & DkMemBlockFlags_Image) ? kImageTail : 0;
    Range r;
    r.size = size;
    if (size > pool.chunkSize / 2)
    {
        r.mem = MakeBlock(size + tail, pool.flags);
        return r;
    }
    for (int pass = 0; pass < 2; ++pass)
    {
        for (Chunk *c : pool.chunks)
            for (auto it = c->free.begin(); it != c->free.end(); ++it)
            {
                const uint32_t start = AlignUp(it->first, alignment);
                const uint32_t end = it->first + it->second;
                if (start >= end || end - start < size)
                    continue;
                const uint32_t at = it->first;
                c->free.erase(it);
                if (start > at)
                    c->free.emplace(at, start - at);
                if (end > start + size)
                    c->free.emplace(start + size, end - (start + size));
                ++c->live;
                r.mem = c->mem;
                r.offset = start;
                r.chunk = c;
                return r;
            }
        // Nothing fits: a new chunk, which the second pass finds (the range is at most half of it).
        Chunk *c = new Chunk();
        c->pool = &pool;
        c->mem = MakeBlock(pool.chunkSize + tail, pool.flags);
        c->free.emplace(0u, pool.chunkSize);
        pool.chunks.push_back(c);
    }
    return r;
}

void Release(const Range &r)
{
    if (!r.mem)
        return;
    if (!r.chunk)
    {
        FreeBlock(r.mem);
        return;
    }
    Chunk *c = r.chunk;
    uint32_t at = r.offset, size = r.size;
    auto next = c->free.lower_bound(at);
    if (next != c->free.end() && at + size == next->first)
    {
        size += next->second;
        next = c->free.erase(next);
    }
    if (next != c->free.begin())
    {
        const auto prev = std::prev(next);
        if (prev->first + prev->second == at)
        {
            at = prev->first;
            size += prev->second;
            c->free.erase(prev);
        }
    }
    c->free.emplace(at, size);
    // An empty chunk goes back, except a pool's last one, which the next allocation would only make again.
    Pool &pool = *c->pool;
    if (--c->live == 0 && pool.chunks.size() > 1)
    {
        FreeBlock(c->mem);
        pool.chunks.erase(std::find(pool.chunks.begin(), pool.chunks.end(), c));
        delete c;
    }
}

void ReleasePools()
{
    for (Pool *pool : {&s_imagePool, &s_dataPool})
    {
        for (Chunk *c : pool->chunks)
        {
            FreeBlock(c->mem);
            delete c;
        }
        pool->chunks.clear();
    }
}

// dkQueueWaitIdle that says why it waits. After a GPU fault the queue's work never completes, so an unbounded wait
// holds the calling thread for good, silently: an upload from the loader thread then keeps the frontend lock and the
// whole game hangs. Every 2 s without completion is logged with the queue's error state; a faulted queue is given up
// on, a healthy busy one (Ryujinx translating shaders) is still waited for, as the caller then reuses the memory.
bool WaitQueue(const char *what)
{
    DkFence fence;
    dkQueueSignalFence(s_queue, &fence, true); // `true` flushes the GPU caches; dkQueueFlush submits
    dkQueueFlush(s_queue);
    static int logged = 0;
    for (int waited = 2;; waited += 2)
    {
        const DkResult r = dkFenceWait(&fence, 2000000000);
        if (r == DkResult_Success)
            return true;
        const bool faulted = dkQueueIsInErrorState(s_queue);
        if (logged < 32)
        {
            ++logged;
            Log("%s: GPU still busy after %d s (result %d), queue %s", what, waited, int(r),
                faulted ? "in error state (GPU fault): giving up" : "not in error state");
        }
        if (faulted || r != DkResult_Timeout)
            return false;
    }
}

DkImageFormat MapFormat(Format f)
{
    switch (f)
    {
    case Format::BGRA8:
    case Format::BGRX8:
    case Format::RGBA8:
        return DkImageFormat_RGBA8_Unorm;
    case Format::B5G6R5:
        return DkImageFormat_RGB565_Unorm;
    case Format::B5G5R5A1:
        return DkImageFormat_RGB5A1_Unorm;
    case Format::R8:
        return DkImageFormat_R8_Unorm;
    case Format::RG8:
        return DkImageFormat_RG8_Unorm;
    case Format::RG16:
        return DkImageFormat_RG16_Unorm;
    case Format::RGBA16:
        return DkImageFormat_RGBA16_Unorm;
    case Format::R16F:
        return DkImageFormat_R16_Float;
    case Format::RG16F:
        return DkImageFormat_RG16_Float;
    case Format::RGBA16F:
        return DkImageFormat_RGBA16_Float;
    case Format::R32F:
        return DkImageFormat_R32_Float;
    case Format::BC1:
        return DkImageFormat_RGBA_BC1;
    case Format::BC2:
        return DkImageFormat_RGBA_BC2;
    case Format::BC3:
        return DkImageFormat_RGBA_BC3;
    case Format::D16:
        return DkImageFormat_Z16;
    case Format::D24S8:
        return DkImageFormat_Z24S8;
    default:
        return DkImageFormat_RGBA8_Unorm;
    }
}

DkBlendFactor MapFactor(Blend b)
{
    switch (b)
    {
    case Blend::Zero: return DkBlendFactor_Zero;
    case Blend::One: return DkBlendFactor_One;
    case Blend::SrcColor: return DkBlendFactor_SrcColor;
    case Blend::InvSrcColor: return DkBlendFactor_InvSrcColor;
    case Blend::SrcAlpha: return DkBlendFactor_SrcAlpha;
    case Blend::InvSrcAlpha: return DkBlendFactor_InvSrcAlpha;
    case Blend::DstAlpha: return DkBlendFactor_DstAlpha;
    case Blend::InvDstAlpha: return DkBlendFactor_InvDstAlpha;
    case Blend::DstColor: return DkBlendFactor_DstColor;
    case Blend::InvDstColor: return DkBlendFactor_InvDstColor;
    case Blend::SrcAlphaSat: return DkBlendFactor_SrcAlphaSaturate;
    case Blend::Constant: return DkBlendFactor_ConstColor;
    case Blend::InvConstant: return DkBlendFactor_InvConstColor;
    }
    return DkBlendFactor_One;
}

DkBlendOp MapBlendOp(BlendOp o)
{
    switch (o)
    {
    case BlendOp::Add: return DkBlendOp_Add;
    case BlendOp::Subtract: return DkBlendOp_Sub;
    case BlendOp::RevSubtract: return DkBlendOp_RevSub;
    case BlendOp::Min: return DkBlendOp_Min;
    case BlendOp::Max: return DkBlendOp_Max;
    }
    return DkBlendOp_Add;
}

DkCompareOp MapCompare(Compare c)
{
    switch (c)
    {
    case Compare::Never: return DkCompareOp_Never;
    case Compare::Less: return DkCompareOp_Less;
    case Compare::Equal: return DkCompareOp_Equal;
    case Compare::LessEqual: return DkCompareOp_Lequal;
    case Compare::Greater: return DkCompareOp_Greater;
    case Compare::NotEqual: return DkCompareOp_NotEqual;
    case Compare::GreaterEqual: return DkCompareOp_Gequal;
    case Compare::Always: return DkCompareOp_Always;
    }
    return DkCompareOp_Always;
}

DkStencilOp MapStencil(StencilOp o)
{
    switch (o)
    {
    case StencilOp::Keep: return DkStencilOp_Keep;
    case StencilOp::Zero: return DkStencilOp_Zero;
    case StencilOp::Replace: return DkStencilOp_Replace;
    case StencilOp::IncrSat: return DkStencilOp_Incr;
    case StencilOp::DecrSat: return DkStencilOp_Decr;
    case StencilOp::Invert: return DkStencilOp_Invert;
    case StencilOp::Incr: return DkStencilOp_IncrWrap;
    case StencilOp::Decr: return DkStencilOp_DecrWrap;
    }
    return DkStencilOp_Keep;
}

DkPrimitive MapPrimitive(Primitive p)
{
    switch (p)
    {
    case Primitive::PointList: return DkPrimitive_Points;
    case Primitive::LineList: return DkPrimitive_Lines;
    case Primitive::LineStrip: return DkPrimitive_LineStrip;
    case Primitive::TriangleList: return DkPrimitive_Triangles;
    case Primitive::TriangleStrip: return DkPrimitive_TriangleStrip;
    case Primitive::TriangleFan: return DkPrimitive_TriangleFan;
    }
    return DkPrimitive_Triangles;
}

void MapAttrib(AttribType t, DkVtxAttribSize *size, DkVtxAttribType *type, bool *bgra)
{
    *bgra = false;
    switch (t)
    {
    case AttribType::Float1: *size = DkVtxAttribSize_1x32; *type = DkVtxAttribType_Float; return;
    case AttribType::Float2: *size = DkVtxAttribSize_2x32; *type = DkVtxAttribType_Float; return;
    case AttribType::Float3: *size = DkVtxAttribSize_3x32; *type = DkVtxAttribType_Float; return;
    case AttribType::Float4: *size = DkVtxAttribSize_4x32; *type = DkVtxAttribType_Float; return;
    case AttribType::UByte4: *size = DkVtxAttribSize_4x8; *type = DkVtxAttribType_Uscaled; return;
    case AttribType::UByte4N: *size = DkVtxAttribSize_4x8; *type = DkVtxAttribType_Unorm; return;
    case AttribType::UByte4NBGRA: *size = DkVtxAttribSize_4x8; *type = DkVtxAttribType_Unorm; *bgra = true; return;
    case AttribType::Short2: *size = DkVtxAttribSize_2x16; *type = DkVtxAttribType_Sscaled; return;
    case AttribType::Short4: *size = DkVtxAttribSize_4x16; *type = DkVtxAttribType_Sscaled; return;
    case AttribType::Short2N: *size = DkVtxAttribSize_2x16; *type = DkVtxAttribType_Snorm; return;
    case AttribType::Short4N: *size = DkVtxAttribSize_4x16; *type = DkVtxAttribType_Snorm; return;
    case AttribType::UShort2N: *size = DkVtxAttribSize_2x16; *type = DkVtxAttribType_Unorm; return;
    case AttribType::UShort4N: *size = DkVtxAttribSize_4x16; *type = DkVtxAttribType_Unorm; return;
    case AttribType::Half2: *size = DkVtxAttribSize_2x16; *type = DkVtxAttribType_Float; return;
    case AttribType::Half4: *size = DkVtxAttribSize_4x16; *type = DkVtxAttribType_Float; return;
    }
    *size = DkVtxAttribSize_4x32;
    *type = DkVtxAttribType_Float;
}

// One backing store of a buffer. A buffer renames to another store when an upload must not reach memory that
// recorded or running work still reads (Upload::Discard / Upload::Ordered), as a D3D9 driver does.
struct BufferStore
{
    Range mem;
    DkGpuAddr gpu = 0;
    uint8_t *cpu = nullptr;
    uint32_t busySerial = 0; // the last frame that recorded a read of this store
};

struct Buffer : gb::Buffer
{
    DkGpuAddr gpu = 0; // the current store's, which draws bind
    uint32_t size = 0;
    BufferType type = BufferType::Vertex;
    mutable std::vector<BufferStore> stores; // empty for the uniform ring, which manages its own memory
    uint32_t cur = 0;
};

struct Texture : gb::Texture
{
    Range mem;
    DkImage image = {};
    DkImageLayout layout = {};
    TextureDesc desc = {};
    int descId = 0;        // index in the image-descriptor pool (0 = white placeholder)
    bool uploaded = false; // true once real pixels landed, or for a render target (sampled as-is)
    DkImageFormat dkFormat = DkImageFormat_RGBA8_Unorm; // the storage format actually used
};

struct Shader : gb::Shader
{
    DkShader shader = {};
    bool valid = false;
    uint64_t hash = 0;
    // Generic attribute components from the Maxwell program header (bit 4*attr+comp): written by a vertex shader,
    // read by a pixel shader.
    uint64_t attrMask[2] = {};
};

struct Sampler : gb::Sampler
{
    DkSampler sampler = {};
    int descId = 0; // index in the sampler-descriptor pool (0 = default sampler)
};

struct Query : gb::Query
{
    QueryType type = QueryType::Occlusion;
};

struct Pipeline : gb::Pipeline
{
    const Shader *vertex = nullptr;
    const Shader *pixel = nullptr;
    DkVtxAttribState attribs[MAX_ATTRIBS] = {};
    uint32_t attribCount = 0;
    uint32_t streamCount = 0;
    DkBlendState blend = {};
    DkColorState colorState = {};
    DkColorWriteState colorWrite = {};
    DkDepthStencilState depthStencil = {};
    DkRasterizerState raster = {};
    float biasConstant = 0.0f, biasSlope = 0.0f; // dkCmdBufSetDepthBias, when raster.depthBiasEnableMask is set
    uint8_t stencilReadMask = 0xFF, stencilWriteMask = 0xFF;
    Compare depthFunc = Compare::Always; // as the contract gave it (the frame trace logs it)
    bool scissorTest = false;            // RasterState::scissor: whether DrawState::scissor clips at all
    bool valid = false;
};

struct Swapchain : gb::Swapchain
{
    DkMemBlock fbMem = nullptr;
    DkImage fb[kFbCount] = {};
    DkSwapchain sc = nullptr;
    DkMemBlock cmdMem[kFramesInFlight] = {};
    DkCmdBuf cmds[kFramesInFlight] = {};
    DkFence fences[kFramesInFlight] = {};
    bool submitted[kFramesInFlight] = {};
    unsigned slot = 0;   // the slot being recorded, or last recorded
    DkCmdBuf cmd = nullptr; // cmds[slot]
    bool recording = false;
    uint16_t width = 0, height = 0;
};

Swapchain *s_swapchain = nullptr;

// Frame serials: the frame being recorded (or last recorded), and the last one the GPU is known to have finished
// (BeginFrame waits for the frame that last used its slot). Memory the engine frees waits in s_pendingFree, tagged
// with the frame being recorded then, until the GPU is past that frame.
uint32_t s_frameSerial = 0, s_completedSerial = 0;
struct PendingFree
{
    uint32_t serial;
    Range range;
};
std::vector<PendingFree> s_pendingFree;

void FreeLater(const Range &r)
{
    s_pendingFree.push_back({s_frameSerial, r});
}

// Releases what the GPU is past (everything with `all`).
void ReleaseCompleted(bool all)
{
    size_t kept = 0;
    for (const PendingFree &f : s_pendingFree)
        if (all || f.serial <= s_completedSerial)
            Release(f.range);
        else
            s_pendingFree[kept++] = f;
    s_pendingFree.resize(kept);
}
uint32_t s_renames = 0; // buffer renames so far (logged with Present)

void MarkRead(const Buffer *b)
{
    if (!b->stores.empty())
        b->stores[b->cur].busySerial = s_frameSerial;
}

// Per-frame uniform memory (bump, reset each frame), wrapped in one persistent Buffer the frontend's UniformSlice
// points into: one kUboRingSize ring per frame slot, the slot's at s_uboBase.
DkMemBlock s_uboMem = nullptr;
uint8_t *s_uboCpu = nullptr;
DkGpuAddr s_uboGpu = 0;
uint32_t s_uboBase = 0, s_uboNext = 0;
uint32_t s_uboOverflows = 0; // uniform allocations refused this frame (the ring was full): logged with Present
Buffer s_uboBuffer;

// Uploads recorded into the frame being recorded: one staging ring per frame slot, the slot's at s_frameStageBase.
constexpr uint32_t kFrameStageSize = 16 << 20;
DkMemBlock s_frameStageMem = nullptr;
uint8_t *s_frameStageCpu = nullptr;
DkGpuAddr s_frameStageGpu = 0;
uint32_t s_frameStageBase = 0, s_frameStageNext = 0;
uint32_t s_inFrameUploads = 0, s_syncUploads = 0; // logged with Present

// Texture descriptor pools: each Texture and Sampler gets a persistent id (assigned at creation) that a draw turns
// into a handle with dkMakeTextureHandle. Id 0 is a white 1x1 placeholder image / default sampler, used for a null
// binding and for a sampled texture whose pixels have not been uploaded yet (so geometry is still visible).
constexpr uint32_t kImgPoolCap = 16384; // sampled textures + render targets a map creates
constexpr uint32_t kSmpPoolCap = 1024;
DkMemBlock s_dummyMem = nullptr;
DkImage s_dummyImage = {};
DkMemBlock s_imgPoolMem = nullptr, s_smpPoolMem = nullptr;
uint8_t *s_imgPoolCpu = nullptr, *s_smpPoolCpu = nullptr;
DkGpuAddr s_imgDescGpu = 0, s_smpDescGpu = 0;
uint32_t s_imgNext = 1, s_smpNext = 1; // id 0 reserved for the placeholder

DkImageSwizzle MapSwizzle(Source s)
{
    switch (s)
    {
    case Source::R: return DkImageSwizzle_Red;
    case Source::G: return DkImageSwizzle_Green;
    case Source::B: return DkImageSwizzle_Blue;
    case Source::A: return DkImageSwizzle_Alpha;
    case Source::Zero: return DkImageSwizzle_Zero;
    case Source::One: return DkImageSwizzle_One;
    }
    return DkImageSwizzle_Zero;
}

// `swizzle` (sampled textures only): how the shader's channels read the stored ones -- the contract's way of serving
// D3DFMT_L8 / A8 / A8L8 from R8 / RG8 (gfx_backend.h).
void MakeImageDesc(DkImageDescriptor *desc, const DkImage *img, const Swizzle *swizzle)
{
    DkImageView view;
    dkImageViewDefaults(&view, img);
    if (swizzle)
    {
        view.swizzle[0] = MapSwizzle(swizzle->r);
        view.swizzle[1] = MapSwizzle(swizzle->g);
        view.swizzle[2] = MapSwizzle(swizzle->b);
        view.swizzle[3] = MapSwizzle(swizzle->a);
    }
    dkImageDescriptorInitialize(desc, &view, false, false);
}

void WriteImageDesc(uint32_t id, const DkImage *img, const Swizzle *swizzle = nullptr)
{
    MakeImageDesc(reinterpret_cast<DkImageDescriptor *>(s_imgPoolCpu) + id, img, swizzle);
}

// Texture upload outside a frame (the load, before frames flow): the pixels are repacked into a staging buffer (tight,
// no row padding) and the copies batched on a dedicated command buffer, submitted and waited for once per batch
// (FlushUploads) instead of once per upload: when the staging or the batch is full, and before anything that may
// read the textures is submitted.
constexpr uint32_t kStageCap = 32 << 20;
constexpr uint32_t kUpCmdSize = 256 << 10;
constexpr uint32_t kUpBatchMax = 128; // copies per batch, well within kUpCmdSize
DkMemBlock s_stageMem = nullptr, s_upCmdMem = nullptr;
uint8_t *s_stageCpu = nullptr;
DkGpuAddr s_stageGpu = 0;
DkCmdBuf s_upCmd = nullptr;
uint32_t s_stageNext = 0, s_upPending = 0, s_upFlushes = 0;

// GPU time of each frame: a timestamp report as the frame starts and one before it is presented (16 bytes each: a
// value, then the GPU timestamp in ticks of 384/625 ns), read once the slot's fence has passed. With the time
// BeginFrame waited for that fence, it tells a GPU-bound frame from a CPU-bound one.
DkMemBlock s_timerMem = nullptr;
const volatile uint64_t *s_timerCpu = nullptr;
DkGpuAddr s_timerGpu = 0;
uint64_t s_gpuNsSum = 0, s_gpuNsMax = 0, s_waitNsSum = 0, s_waitNsMax = 0;
uint32_t s_gpuFrames = 0, s_waitFrames = 0;
// Arm ASR's GPU time, job by job: a timestamp before each job and one after its barrier (a frame may run ASR's jobs in
// several calls), per frame slot, summed by kind (a pass, or ASR's clears and copies), logged with the frame's GPU time.
constexpr uint32_t kAsrTimerCap = 32;
enum : uint8_t
{
    kAsrKindClear = 8, // after FfxmFsr2Pass's 0..7
    kAsrKindCopy,
    kAsrKindCount
};
DkMemBlock s_asrTimerMem = nullptr;
uint32_t s_asrTimerJobs[kFramesInFlight] = {};
uint8_t s_asrTimerKind[kFramesInFlight][kAsrTimerCap] = {};
uint64_t s_asrKindNs[kAsrKindCount] = {};
uint32_t s_asrKindJobs[kAsrKindCount] = {};
uint32_t s_asrTimedFrames = 0;

// Submits the batched uploads and waits for them: the staging they read becomes free.
void FlushUploads()
{
    if (!s_upPending)
        return;
    // Later work samples the images and reads the descriptors the batch repointed.
    dkCmdBufBarrier(s_upCmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    dkQueueSubmitCommands(s_queue, dkCmdBufFinishList(s_upCmd));
    WaitQueue("upload");
    dkCmdBufClear(s_upCmd); // resets recording; the memory added once at init stays
    s_upPending = 0;
    s_stageNext = 0;
    ++s_upFlushes;
}

// Keyed by the PipelineDesc's bytes. The draw path looks a pipeline up whenever the frontend's state changed (about 430
// times a frame on Kino): a std::string key built for each lookup was a heap allocation each time, 98 % of the game's
// C++ allocations (console perf line, 2026-11-28). Lookups go through a string_view; only a new pipeline stores a key.
struct PipelineKeyHash
{
    using is_transparent = void;
    size_t operator()(std::string_view key) const
    {
        return std::hash<std::string_view>()(key);
    }
};
std::unordered_map<std::string, Pipeline *, PipelineKeyHash, std::equal_to<>> s_pipelines;
std::unordered_map<std::string, Sampler *> s_samplers;

void FillCaps()
{
    s_caps = {};
    s_caps.device = "deko3d (Tegra X1, Maxwell)";
    s_caps.maxTextureSize = 16384;
    s_caps.maxSamples = 1;
    s_caps.memoryBytes = 0;
    s_caps.temporalUpscale = true; // Arm ASR (TemporalUpscale); a failure is logged and falls back to FSR 1.0
    for (int f = 1; f < static_cast<int>(Format::Count); ++f)
    {
        const Format fmt = static_cast<Format>(f);
        uint8_t flags = FORMAT_SAMPLED | FORMAT_FILTERABLE;
        flags |= (fmt == Format::D16 || fmt == Format::D24S8) ? FORMAT_DEPTH_TARGET : FORMAT_COLOR_TARGET;
        s_caps.formatFlags[f] = flags;
    }
}

int s_dbgPass = 0, s_dbgDraw = 0, s_dbgPresent = 0; // log the first few of each to find where a frame hangs
int s_drawTotal = 0; // cumulative DrawIndexed calls, logged at each Present to read draws-per-frame

// One-shot framebuffer dump: copy the presented image to a buffer and write it as a PPM on the SD, to see offline
// what actually reaches the screen (Ryujinx's GL/Vulkan surface is not capturable by a host screenshot). Debug only.
DkMemBlock s_dumpMem = nullptr;
bool s_dumpPending = false, s_dumpBgra = false;
uint32_t s_dumpW = 0, s_dumpH = 0, s_dumpLabel = 0, s_dumpIdx = 0;
// Seconds since the first Present at which the presented image is dumped, and the one-frame trace runs. Both only
// run when sdmc:/switch/bo1zm/deko3d_debug exists: each stalls a frame. The trace wants a world frame: a console
// launched with +devmap is in game ~60 s after its first Present, Ryujinx ~120 s.
const uint32_t kDumpAt[] = {15, 30, 150, 210, 270};
bool s_debugCaptures = false;
// When the one-frame traces run; the label names their pass crops. To compare a change on the console in one run,
// add a trace and switch the change on for that frame only (BindDraw sees s_frameTrace and the trace index).
struct TraceRun
{
    uint32_t at;
    const char *what;
};
const TraceRun kTraces[] = {{100, "world"}};
uint32_t s_traceIdx = 0;
const char *s_traceWhat = "";

// The current pass's attachment size and colour-target count (Clear covers them), and a one-frame trace of a world
// frame's passes, draws and clears (debug).
uint32_t s_passW = 0, s_passH = 0, s_passColors = 0;
int s_passIdx = 0, s_passDraws = 0;
bool s_frameTrace = false;

// The colour target of a few passes of the traced frame, copied out and written as PPMs after its Present (debug).
struct PassCap
{
    uint32_t offset, w, h, bpp;
    int pass;
    bool bgra;
};
constexpr uint32_t kPassCapSize = 96u << 20; // every 16:9 pass of the traced frame, RGBA16 ones at 8 bytes a texel
DkMemBlock s_passCapMem = nullptr;
std::vector<PassCap> s_passCaps;
uint32_t s_passCapNext = 0;
bool s_passCapPending = false;
// The traced frame (deko3d_debug) reads back the centre texel of every ASR texture after its dispatch, to find the pass
// where the values go wrong: copied after the jobs, logged once the frame's fence has passed (Present).
struct AsrProbe
{
    char name[40];
    DkImageFormat format;
    uint32_t offset;
};
std::vector<AsrProbe> s_asrProbes;
DkMemBlock s_asrProbeMem = nullptr;
constexpr uint32_t kAsrProbeStride = 256, kAsrProbeCap = 64;
const Texture *s_passColor0 = nullptr;

// Dumps go out as hex lines between "IMG WxH label" and "IMGEND label", downscaled 4x unless cropped, to both logs:
// on Ryujinx SD writes can fail with EIO once a map is loaded while the debug string reaches the emulator's log; on a
// console the debug string reaches nothing and the SD boot log has them. Reassemble on the PC.
void EmitImageLine(char *line, int n, int prefix)
{
    // The debug string in pieces of 80 pixels, as an emulator's log takes them; the SD one line at a time, which
    // keeps the flushes per image few enough that a capture does not stall the game for long.
    char piece[512];
    std::memcpy(piece, line, size_t(prefix));
    for (int at = prefix; at < n; at += 480)
    {
        const int len = n - at < 480 ? n - at : 480;
        std::memcpy(piece + prefix, line + at, size_t(len));
        svcOutputDebugString(piece, size_t(prefix + len));
    }
    line[n] = '\n';
    line[n + 1] = '\0';
    Switch_BootLogWrite(line);
}

void LogImage(const char *label, const uint8_t *px, uint32_t w, uint32_t h, bool bgra, uint32_t bpp = 4,
              uint32_t kStep = 4, uint32_t x0 = 0, uint32_t y0 = 0, uint32_t cw = 0, uint32_t chgt = 0)
{
    if (!cw || !chgt)
        cw = w, chgt = h;
    const uint32_t ow = cw / kStep, oh = chgt / kStep;
    const uint32_t hi = bpp == 8 ? 1 : 0, ch = bpp == 8 ? 2 : 1; // RGBA16: keep each channel's high byte
    Log("IMG %ux%u %s", ow, oh, label);
    static const char hex[] = "0123456789abcdef";
    char line[8192];
    const int prefix = snprintf(line, sizeof(line), "[gb-deko3d] IMGD ");
    int n = prefix;
    for (uint32_t y = 0; y < oh; ++y)
        for (uint32_t x = 0; x < ow; ++x)
        {
            const uint8_t *p = px + ((y0 + size_t(y) * kStep) * w + x0 + size_t(x) * kStep) * bpp;
            const uint8_t rgb[3] = {p[(bgra ? 2 : 0) * ch + hi], p[1 * ch + hi], p[(bgra ? 0 : 2) * ch + hi]};
            for (uint8_t c : rgb)
            {
                line[n++] = hex[c >> 4];
                line[n++] = hex[c & 15];
            }
            if (n >= prefix + 7680)
            {
                EmitImageLine(line, n, prefix);
                n = prefix;
            }
        }
    if (n > prefix)
        EmitImageLine(line, n, prefix);
    Log("IMGEND %s", label);
}

// The 3D state the frame's command buffer last set, so that BindDraw sends only what changed. Invalid (everything
// sent again) at each frame's start and after anything else that sets 3D state (BeginPass: targets, viewport,
// scissor; Clear: scissor) or interposes copies (uploads, blits, present).
struct BoundState
{
    bool valid = false;
    const Shader *vertex = nullptr, *pixel = nullptr;
    DkRasterizerState raster = {};
    DkColorState colorState = {};
    DkColorWriteState colorWrite = {};
    DkDepthStencilState depthStencil = {};
    DkBlendState blend = {};
    bool rasterSet = false, colorStateSet = false, colorWriteSet = false, depthStencilSet = false, blendSet = false;
    bool biasSet = false;
    float biasConstant = 0.0f, biasSlope = 0.0f;
    DkVtxAttribState attribs[MAX_ATTRIBS] = {};
    uint32_t attribCount = ~0u;
    DkVtxBufferState vbs[MAX_STREAMS] = {};
    uint32_t streamCount = ~0u;
    DkGpuAddr vbAddr[MAX_STREAMS] = {};
    uint32_t vbSize[MAX_STREAMS] = {};
    DkGpuAddr vsUbo = 0, psUbo = 0;
    uint32_t vsUboSize = 0, psUboSize = 0;
    DkResHandle textures[MAX_TEXTURES] = {};
    bool texturesSet = false;
    DkViewport viewport = {};
    DkScissor scissor = {};
    bool viewportSet = false, scissorSet = false;
    bool stencilSet = false;
    uint8_t stencilWrite = 0, stencilRef = 0, stencilRead = 0;
    float blendConst[4] = {};
    bool blendConstSet = false;
    DkIdxFormat idxFormat = DkIdxFormat_Uint16;
    DkGpuAddr idxAddr = 0;
};
BoundState s_bound;
uint32_t s_shaderBinds = 0; // logged with Present: shader binds against draws shows what the cache saves

void InvalidateBound()
{
    s_bound.valid = false;
}

// Whether `next` differs from the copy in `last` (then `last` takes it). A struct's padding may differ between two
// logically equal states: that only costs a redundant bind.
template <typename T> bool Changed(T *last, const T *next, bool *set)
{
    if (*set && !std::memcmp(last, next, sizeof(T)))
        return false;
    std::memcpy(last, next, sizeof(T));
    *set = true;
    return true;
}

void BeginFrame(Swapchain *s)
{
    if (s->recording)
        return;
    // The frame about to be recorded reuses the slot of the frame kFramesInFlight before it: wait for that one only,
    // so the GPU runs the previous frame while this one is recorded.
    const uint32_t serial = s_frameSerial + 1;
    const unsigned slot = serial % kFramesInFlight;
    bool idle = true;
    if (s->submitted[slot])
    {
        // A finite wait so a GPU fault degrades (the frame proceeds, logging continues) instead of freezing the app
        // on an infinite wait, which is how a bad draw used to look like a hang.
        const uint64_t waitStart = armGetSystemTick();
        const DkResult r = dkFenceWait(&s->fences[slot], 2000000000); // 2 s
        const uint64_t waitNs = armTicksToNs(armGetSystemTick() - waitStart);
        s_waitNsSum += waitNs;
        s_waitNsMax = waitNs > s_waitNsMax ? waitNs : s_waitNsMax;
        ++s_waitFrames;
        if (r != DkResult_Success)
            Log("fence wait result %d (GPU may have faulted on an earlier frame), queue %s", int(r),
                dkQueueIsInErrorState(s_queue) ? "in error state" : "not in error state");
        idle = r == DkResult_Success;
        if (idle && s_timerCpu)
        {
            const volatile uint64_t *report = s_timerCpu + slot * 4; // start {value, ticks}, end {value, ticks}
            const uint64_t start = report[1], end = report[3];
            if (end > start)
            {
                const uint64_t ns = (end - start) * 625 / 384;
                s_gpuNsSum += ns;
                s_gpuNsMax = ns > s_gpuNsMax ? ns : s_gpuNsMax;
                ++s_gpuFrames;
            }
        }
        if (idle && s_asrTimerMem && s_asrTimerJobs[slot])
        {
            const volatile uint64_t *report =
                static_cast<const volatile uint64_t *>(dkMemBlockGetCpuAddr(s_asrTimerMem)) + slot * kAsrTimerCap * 4;
            for (uint32_t j = 0; j < s_asrTimerJobs[slot]; ++j)
            {
                const uint64_t start = report[j * 4 + 1], end = report[j * 4 + 3]; // {value, ticks} twice
                if (end >= start)
                {
                    s_asrKindNs[s_asrTimerKind[slot][j]] += (end - start) * 625 / 384;
                    ++s_asrKindJobs[s_asrTimerKind[slot][j]];
                }
            }
            ++s_asrTimedFrames;
        }
        s_asrTimerJobs[slot] = 0;
    }
    // Only once that frame is known finished (and every frame before it, the queue runs in order): stores it read
    // become free and the memory freed up to it goes.
    if (idle && serial >= kFramesInFlight)
    {
        s_completedSerial = serial - kFramesInFlight;
        ReleaseCompleted(false);
    }
    s_frameSerial = serial;
    s->slot = slot;
    s->cmd = s->cmds[slot];
    dkCmdBufClear(s->cmd);
    dkCmdBufAddMemory(s->cmd, s->cmdMem[slot], 0, kCmdMemSize);
    s_uboBase = slot * kUboRingSize;
    s_uboNext = 0;
    s_frameStageBase = slot * kFrameStageSize;
    s_frameStageNext = 0;
    InvalidateBound();
    // Since the last frame the CPU rewrote descriptors (an upload repoints a texture from the placeholder to its
    // image), texel data (uploads) and the uniform ring / dynamic buffers: drop the GPU caches that could hold the old
    // contents before this frame reads them.
    dkCmdBufBarrier(s->cmd, DkBarrier_None,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader |
                        DkInvalidateFlags_L2Cache);
    // Bind the descriptor pools for the whole frame; every draw's textures index into them by id.
    dkCmdBufBindImageDescriptorSet(s->cmd, s_imgDescGpu, kImgPoolCap);
    dkCmdBufBindSamplerDescriptorSet(s->cmd, s_smpDescGpu, kSmpPoolCap);
    if (s_timerGpu)
        dkCmdBufReportCounter(s->cmd, DkCounter_Timestamp, s_timerGpu + slot * 32);
    s->recording = true;
}

constexpr uint32_t kDkshMagic = 0x48534B44, kProgHeaderSize = 64;

// The scratch (local) memory per warp a DKSH's programs need: the program header's per_warp_scratch_sz.
uint32_t DkshScratchPerWarp(const unsigned char *dksh, uint32_t size)
{
    uint32_t hdr[6];
    if (size < sizeof(hdr))
        return 0;
    std::memcpy(hdr, dksh, sizeof(hdr));
    const uint32_t controlSize = hdr[2], programsOff = hdr[4], programs = hdr[5];
    if (hdr[0] != kDkshMagic || controlSize > size)
        return 0;
    uint32_t most = 0;
    for (uint32_t p = 0; p < programs && programsOff + kProgHeaderSize * (p + 1) <= controlSize; ++p)
    {
        uint32_t prog[6];
        std::memcpy(prog, dksh + programsOff + kProgHeaderSize * p, sizeof(prog));
        most = std::max(most, prog[5]);
    }
    return most;
}

// The most Arm ASR's shaders need. The queue's scratch must hold it: deko3d checks it when a compute shader is bound
// (DkResult_OutOfMemory abort: the lock pass needs 6656 bytes a warp, the default queue has 2048), and never for a
// graphics shader, which would then overrun it (the previous-depth pass needs 4096).
uint32_t AsrScratchPerWarp()
{
    uint32_t most = 0;
#define BO1_ASR_SCRATCH(i) most = std::max(most, DkshScratchPerWarp(asr::kDkshAsrS##i, sizeof(asr::kDkshAsrS##i)));
    BO1_ASR_DKSH_LIST(BO1_ASR_SCRATCH)
#undef BO1_ASR_SCRATCH
    return most;
}
} // namespace

bool Init()
{
    DkDeviceMaker deviceMaker;
    dkDeviceMakerDefaults(&deviceMaker);
    deviceMaker.cbDebug = &DebugCallback; // no-op with the release libdeko3d; validates with libdeko3dd
    s_device = dkDeviceCreate(&deviceMaker);
    if (!s_device)
    {
        Log("dkDeviceCreate failed");
        return false;
    }
    DkQueueMaker queueMaker; // graphics + compute + scratch, as the defaults
    dkQueueMakerDefaults(&queueMaker, s_device);
    // Zcull (the coarse per-tile depth cull) was off while the console's per-warp blue specks were investigated; they
    // came from uam's dual issue (UseMesaSchedule), not from Zcull. It is on again, which the depth prepass profits
    // from most; sdmc:/switch/bo1zm/no_zcull turns it off, to compare or if culled tiles ever show.
    if (FILE *f = std::fopen("sdmc:/switch/bo1zm/no_zcull", "rb"))
    {
        std::fclose(f);
        queueMaker.flags |= DkQueueFlags_DisableZcull;
    }
    Log("Zcull %s", (queueMaker.flags & DkQueueFlags_DisableZcull) ? "off (no_zcull)" : "on");
    const uint32_t scratch = AlignUp(AsrScratchPerWarp(), DK_PER_WARP_SCRATCH_MEM_ALIGNMENT);
    if (scratch > queueMaker.perWarpScratchMemorySize)
        queueMaker.perWarpScratchMemorySize = scratch;
    Log("scratch memory %u bytes a warp (Arm ASR's shaders need %u)", queueMaker.perWarpScratchMemorySize,
        AsrScratchPerWarp());
    s_queue = dkQueueCreate(&queueMaker);
    if (!s_queue)
    {
        Log("dkQueueCreate failed");
        dkDeviceDestroy(s_device);
        s_device = nullptr;
        return false;
    }
    FillCaps();
    if (FILE *f = std::fopen("sdmc:/switch/bo1zm/deko3d_debug", "rb"))
    {
        std::fclose(f);
        s_debugCaptures = true;
    }
    Log("device up (%s), heap %.1f MB%s", s_caps.device, HeapMB(),
        s_debugCaptures ? "; timed frame dumps and trace on (deko3d_debug)" : "");
    return true;
}

void Shutdown()
{
    if (s_queue)
    {
        FlushUploads();
        dkQueueWaitIdle(s_queue);
        dkQueueDestroy(s_queue);
        s_queue = nullptr;
    }
    for (DkMemBlock b : s_codeBlocks)
        FreeBlock(b);
    s_codeBlocks.clear();
    ReleaseCompleted(true);
    ReleasePools();
    s_codeOffset = 0;
    if (s_device)
    {
        dkDeviceDestroy(s_device);
        s_device = nullptr;
    }
}

const Caps &GetCaps()
{
    return s_caps;
}

const char *Name()
{
    return "deko3d";
}

// ---- resources

namespace
{
bool MakeStore(uint32_t size, BufferStore *store)
{
    store->mem = Allocate(s_dataPool, size, DK_UNIFORM_BUF_ALIGNMENT);
    if (!store->mem.mem)
        return false;
    store->gpu = dkMemBlockGetGpuAddr(store->mem.mem) + store->mem.offset;
    store->cpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(store->mem.mem)) + store->mem.offset;
    return true;
}
} // namespace

gb::Buffer *CreateBuffer(const BufferDesc &desc)
{
    Buffer *b = new Buffer();
    b->size = desc.size;
    b->type = desc.type;
    BufferStore store;
    if (!MakeStore(desc.size, &store))
    {
        delete b;
        return nullptr;
    }
    b->stores.push_back(store);
    b->gpu = store.gpu;
    return b;
}

void DestroyBuffer(gb::Buffer *buffer)
{
    Buffer *b = static_cast<Buffer *>(buffer);
    if (!b)
        return;
    // Recorded or running work may still read it: free the memory once the GPU is past this frame.
    for (const BufferStore &store : b->stores)
        FreeLater(store.mem);
    delete b;
}

void UploadBuffer(gb::Buffer *buffer, uint32_t offset, const void *data, uint32_t size, Upload mode)
{
    Buffer *b = static_cast<Buffer *>(buffer);
    if (!b || b->stores.empty() || offset + size > b->size)
        return;
    // The whole frame is recorded before it is submitted, so a draw recorded earlier in this frame (or a frame still
    // running) reads the current store when the GPU gets to it, after this write. Discard (old contents dead to the
    // caller) and Ordered (earlier work keeps the old contents) therefore go to a store nothing reads, which later
    // draws bind; NoOverwrite promises the range is not read, so it writes in place.
    if (mode != Upload::NoOverwrite && b->stores[b->cur].busySerial > s_completedSerial)
    {
        uint32_t next = uint32_t(b->stores.size());
        for (uint32_t i = 0; i < b->stores.size(); ++i)
            if (i != b->cur && b->stores[i].busySerial <= s_completedSerial)
            {
                next = i;
                break;
            }
        BufferStore fresh;
        if (next == b->stores.size() && MakeStore(b->size, &fresh))
            b->stores.push_back(fresh);
        if (next < b->stores.size())
        {
            if (mode == Upload::Ordered)
                std::memcpy(b->stores[next].cpu, b->stores[b->cur].cpu, b->size);
            b->cur = next;
            b->gpu = b->stores[next].gpu;
            ++s_renames;
        }
        else
            Log("UploadBuffer: no memory to rename a %u-byte buffer; writing in place", b->size);
    }
    if (s_frameTrace)
        Log("trace up: buf %p size %u mode %d off %u len %u -> store %u/%u busy %u done %u", (void *)b, b->size,
            int(mode), offset, size, b->cur, uint32_t(b->stores.size()), b->stores[b->cur].busySerial,
            s_completedSerial);
    std::memcpy(b->stores[b->cur].cpu + offset, data, size);
}

gb::Texture *CreateTexture(const TextureDesc &desc)
{
    Texture *t = new Texture();
    t->desc = desc;
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, s_device);
    lm.type = desc.type == TextureType::Tex3D ? DkImageType_3D
              : desc.type == TextureType::Cube ? DkImageType_Cubemap
                                               : DkImageType_2D;
    lm.flags = (desc.usage == Usage::RenderTarget || desc.usage == Usage::DepthStencil)
                   ? (DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine)
                   : 0;
    lm.format = MapFormat(desc.format);
    // Maxwell cannot use the packed 16-bit colour formats as a render target; render into RGBA8 instead (same
    // colours, 32-bit). A texture is sampled through this same image, so the substitution stays consistent.
    if ((lm.flags & DkImageFlags_UsageRender) &&
        (lm.format == DkImageFormat_RGB565_Unorm || lm.format == DkImageFormat_RGB5A1_Unorm))
        lm.format = DkImageFormat_RGBA8_Unorm;
    // A sampled BGRA8/BGRX8 texture is uploaded in the D3D byte order (B, G, R, A): store it in the matching format so
    // sampling returns the right channels (the GL backend converts with GL_BGRA). Render targets keep RGBA8: their
    // storage order is invisible to sampling, and RGBA8 is the target format proven to work here.
    if (!(lm.flags & DkImageFlags_UsageRender))
    {
        if (desc.format == Format::BGRA8)
            lm.format = DkImageFormat_BGRA8_Unorm;
        else if (desc.format == Format::BGRX8)
            lm.format = DkImageFormat_BGRX8_Unorm;
    }
    t->dkFormat = lm.format;
    lm.dimensions[0] = desc.width;
    lm.dimensions[1] = desc.height;
    lm.dimensions[2] = desc.type == TextureType::Tex3D ? desc.depth : 1;
    lm.mipLevels = desc.levels ? desc.levels : 1;
    // deko3d picks a block height from 1.5x the image height: 2 GOBs for 6 to 8 rows (a 32-pixel-tall DXT texture).
    // Its level offsets shrink that block to the level's height for every level, but a copy into level 0 keeps the
    // unshrunk block (ImageInfo::fromImageView adjusts it only past level 0), so level 0's second GOB column lands
    // on level 1: HUD icons sampled from their small mips showed their left half only. Pick the block height level 0
    // fits in: the copies, the level offsets and the sampler then agree.
    if (lm.type != DkImageType_3D && lm.mipLevels > 1 && !(lm.flags & DkImageFlags_UsageRender))
    {
        const uint32_t rows = IsBlockFormat(desc.format) ? (desc.height + 3u) / 4u : desc.height;
        const uint32_t gobs = (rows + rows / 2 + 7) / 8;
        uint32_t tile = gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0;
        while (tile && (8u << (tile - 1)) >= rows)
            --tile;
        lm.flags |= DkImageFlags_CustomTileSize;
        lm.tileSize = DkTileSize(tile);
    }
    if (lm.flags & DkImageFlags_UsageRender)
        Log("CreateTexture RT/DS: Format %d -> DkFmt %d, usage %d, %ux%u", int(desc.format), int(lm.format),
            int(desc.usage), desc.width, desc.height);
    dkImageLayoutInitialize(&t->layout, &lm);
    t->mem = Allocate(s_imagePool, uint32_t(dkImageLayoutGetSize(&t->layout)), dkImageLayoutGetAlignment(&t->layout));
    if (!t->mem.mem)
    {
        delete t;
        return nullptr;
    }
    dkImageInitialize(&t->image, &t->layout, t->mem.mem, t->mem.offset);

    // Give the texture a descriptor id. A render target is sampled as rendered (the final composite reads the scene
    // this way), so its descriptor points at its own image. A sampled texture points at the white placeholder until
    // UploadTexture fills it, so an un-uploaded texture reads white (visible) rather than its empty (black) memory.
    t->uploaded = (lm.flags & DkImageFlags_UsageRender) != 0;
    t->descId = s_imgNext < kImgPoolCap ? s_imgNext++ : 0;
    if (t->uploaded)
        WriteImageDesc(t->descId, &t->image, &t->desc.swizzle);
    else
        WriteImageDesc(t->descId, &s_dummyImage);
    return t;
}

void DestroyTexture(gb::Texture *texture)
{
    Texture *t = static_cast<Texture *>(texture);
    if (!t)
        return;
    FlushUploads(); // a batched copy may still target its memory
    if (t->mem.mem) // recorded or running work may still sample it: free once the GPU is past this frame
        FreeLater(t->mem);
    delete t;
}

void UploadTexture(gb::Texture *handle, uint8_t level, uint8_t layer, const Box &box, const void *data,
                   uint32_t rowPitch, uint32_t slicePitch)
{
    Texture *t = static_cast<Texture *>(handle);
    if (!t || !data || !s_stageCpu)
        return;
    const bool block = IsBlockFormat(t->desc.format);
    const uint32_t depth = box.depth ? box.depth : 1;
    const uint32_t rows = block ? (box.height + 3u) / 4u : box.height;
    const uint32_t rowBytes = (block ? (box.width + 3u) / 4u : box.width) * FormatBytes(t->desc.format);
    const uint32_t total = rowBytes * rows * depth;
    if (total == 0 || total > kStageCap)
        return;
    // While a frame is recorded, the copy goes into it, in order with its draws, from the slot's staging ring: no wait
    // for the GPU. Before, every upload submitted and waited for the queue to go idle (the previous frame included),
    // which stalled the render thread on each texture the game streamed in.
    constexpr uint32_t kStageAlign = 512;
    const uint32_t stageBytes = AlignUp(total, kStageAlign);
    // The game uploads between one Present and the next frame's first draw too: once frames are flowing, that upload
    // opens the next frame (BeginFrame only starts recording; the draws then carry on in it).
    if (Swapchain *s = s_swapchain; s && !s->recording &&
                                    std::any_of(s->submitted, s->submitted + kFramesInFlight, [](bool b) { return b; }))
        BeginFrame(s);
    if (stageBytes > kStageCap)
        return;
    const bool inFrame = s_swapchain && s_swapchain->recording && s_frameStageCpu &&
                         s_frameStageNext + stageBytes <= kFrameStageSize;
    if (!inFrame && s_stageNext + stageBytes > kStageCap)
        FlushUploads();
    uint8_t *const stageCpu =
        inFrame ? s_frameStageCpu + s_frameStageBase + s_frameStageNext : s_stageCpu + s_stageNext;
    const DkGpuAddr stageGpu =
        inFrame ? s_frameStageGpu + s_frameStageBase + s_frameStageNext : s_stageGpu + s_stageNext;
    // Repack tightly into the staging buffer (drop the source's row/slice padding), as the GL backend does.
    for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < rows; ++y)
            std::memcpy(stageCpu + (size_t(z) * rows + y) * rowBytes,
                        static_cast<const uint8_t *>(data) + size_t(z) * slicePitch + size_t(y) * rowPitch, rowBytes);

    static int updbg = 0;
    if (updbg < 5 || updbg % 500 == 0)
        Log("upload #%d: fmt %d %ux%u L%u total=%u", updbg, int(t->desc.format), t->desc.width, t->desc.height, level,
            total);
    ++updbg;

    DkImageView view;
    dkImageViewDefaults(&view, &t->image);
    view.mipLevelOffset = level;
    view.layerOffset = layer;
    const DkImageRect rect = {box.x, box.y, box.z, box.width, box.height, depth};
    const DkCopyBuf srcBuf = {stageGpu, 0, 0}; // tightly packed -> row length / image height = the region's
    if (inFrame)
    {
        // The staging ring's L2 lines are dropped by BeginFrame's barrier, which runs after these CPU writes.
        // Draws recorded earlier may sample the image: they finish before the copy writes it, later ones see it.
        DkCmdBuf cmd = s_swapchain->cmd;
        dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
        dkCmdBufCopyBufferToImage(cmd, &srcBuf, &view, &rect, 0);
        uint32_t invalidate = DkInvalidateFlags_Image;
        if (!t->uploaded)
        {
            // Its descriptor still points at the placeholder, and draws recorded earlier, or a frame the GPU still
            // runs, read it: repoint it in order, after the copy, instead of from the CPU now.
            DkImageDescriptor desc;
            MakeImageDesc(&desc, &t->image, &t->desc.swizzle);
            dkCmdBufPushData(cmd, s_imgDescGpu + uint64_t(t->descId) * sizeof(DkImageDescriptor), &desc,
                             sizeof(desc));
            invalidate |= DkInvalidateFlags_Descriptors;
            t->uploaded = true;
        }
        dkCmdBufBarrier(cmd, DkBarrier_Full, invalidate);
        InvalidateBound();
        s_frameStageNext += stageBytes;
        ++s_inFrameUploads;
        return;
    }
    ++s_syncUploads;
    if (!s_upPending)
    {
        // The staging block is reused at the same addresses and the CPU rewrote it: drop the GPU's L2 copy of the
        // previous batch's data. Work submitted earlier may still sample these images: it finishes first.
        dkCmdBufBarrier(s_upCmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    }
    dkCmdBufCopyBufferToImage(s_upCmd, &srcBuf, &view, &rect, 0);
    if (!t->uploaded)
    {
        // Point its descriptor at its own image once the copy has run (FlushUploads' barrier), not from the CPU now:
        // a frame the GPU still runs may read it.
        DkImageDescriptor desc;
        MakeImageDesc(&desc, &t->image, &t->desc.swizzle);
        dkCmdBufPushData(s_upCmd, s_imgDescGpu + uint64_t(t->descId) * sizeof(DkImageDescriptor), &desc,
                         sizeof(desc));
        t->uploaded = true;
    }
    s_stageNext += stageBytes;
    if (++s_upPending >= kUpBatchMax)
        FlushUploads();
}

const gb::Sampler *GetSampler(const SamplerDesc &desc)
{
    std::string key(reinterpret_cast<const char *>(&desc), sizeof(desc));
    Sampler *&slot = s_samplers[key];
    if (slot)
        return slot;
    slot = new Sampler();
    dkSamplerDefaults(&slot->sampler);
    slot->sampler.minFilter = desc.minFilter == Filter::Linear ? DkFilter_Linear : DkFilter_Nearest;
    slot->sampler.magFilter = desc.magFilter == Filter::Linear ? DkFilter_Linear : DkFilter_Nearest;
    slot->sampler.mipFilter = desc.mipFilter == MipFilter::None      ? DkMipFilter_None
                              : desc.mipFilter == MipFilter::Nearest ? DkMipFilter_Nearest
                                                                     : DkMipFilter_Linear;
    const Address addr[3] = {desc.addressU, desc.addressV, desc.addressW};
    for (int i = 0; i < 3; ++i)
        slot->sampler.wrapMode[i] = addr[i] == Address::Wrap         ? DkWrapMode_Repeat
                                    : addr[i] == Address::Mirror     ? DkWrapMode_MirroredRepeat
                                    : addr[i] == Address::Clamp      ? DkWrapMode_ClampToEdge
                                    : addr[i] == Address::Border     ? DkWrapMode_ClampToBorder
                                                                     : DkWrapMode_MirrorClampToEdge;
    slot->sampler.maxAnisotropy = float(desc.maxAnisotropy ? desc.maxAnisotropy : 1);
    if (desc.depthCompare)
    {
        slot->sampler.compareEnable = true;
        slot->sampler.compareOp = DkCompareOp_Lequal;
    }
    slot->descId = s_smpNext < kSmpPoolCap ? s_smpNext++ : 0;
    dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(s_smpPoolCpu) + slot->descId,
                                  &slot->sampler);
    return slot;
}

namespace
{
// The DKSH's first program header gives the offset of its Maxwell shader program header (SPH) in the code section.
// In the SPH, a vertex shader's OmapGenericVector (0x36) has 4 bits per attribute; a pixel shader's
// ImapGenericVector (0x18) has 2 bits (interpolation mode, 0 = unused) per component.
void ReadAttrMask(Stage stage, const char *code, uint32_t size, uint64_t mask[2])
{
    uint32_t hdr[6];
    if (size < sizeof(hdr))
        return;
    std::memcpy(hdr, code, sizeof(hdr));
    const uint32_t controlSize = hdr[2], programsOff = hdr[4];
    uint32_t entry = 0;
    if (hdr[0] != 0x48534B44 || programsOff + 8 > size) // "DKSH"
        return;
    std::memcpy(&entry, code + programsOff + 4, sizeof(entry));
    if (controlSize + entry + 0x50 > size)
        return;
    const uint8_t *sph = reinterpret_cast<const uint8_t *>(code) + controlSize + entry;
    for (uint32_t a = 0; a < 32; ++a)
        for (uint32_t c = 0; c < 4; ++c)
        {
            const bool used = stage == Stage::Vertex ? ((sph[0x36 + a / 2] >> (4 * (a & 1) + c)) & 1) != 0
                                                     : ((sph[0x18 + a] >> (2 * c)) & 3) != 0;
            if (used)
                mask[a / 16] |= 1ull << (4 * (a % 16) + c);
        }
}

// DKSH layout (deko3d dksh.h): header {magic, header size, control size, code size, programs offset, program count};
// 64-byte program headers {type, entrypoint, num_gprs, constbuf1 offset, constbuf1 size, ...}; then the code section,
// with each program's 0x50-byte Maxwell header at its entrypoint followed by groups of one control word (21 bits per
// instruction: stall, yield, write barrier, read barrier, wait mask, reuse) and three instructions.

// uam schedules differently from the nvc0 compiler of the GL path (Mesa 20.1): it dual-issues an ALU instruction with
// the next TEX/IPA/MUFU/branch (stall 0 + yield), where Mesa's canDualIssue is "TODO: return false", and it decides
// whether a barrier-setting instruction needs 2 cycles from the next instruction in layout order across basic blocks,
// where Mesa takes 2 at every block end. This rewrites the control words to Mesa's rules, slightly stricter: no dual
// issue, and 2 cycles after any instruction that sets a dependency barrier. It only delays issue, so every dependency
// stays covered.
// Returns how many control words changed.
uint32_t UseMesaSchedule(uint8_t *dksh, uint32_t size)
{
    uint32_t hdr[6];
    if (size < sizeof(hdr))
        return 0;
    std::memcpy(hdr, dksh, sizeof(hdr));
    const uint32_t controlSize = hdr[2], codeSize = hdr[3], programsOff = hdr[4], programs = hdr[5];
    if (hdr[0] != kDkshMagic || uint64_t(controlSize) + codeSize > size)
        return 0;
    uint32_t changed = 0;
    for (uint32_t p = 0; p < programs && programsOff + kProgHeaderSize * (p + 1) <= controlSize; ++p)
    {
        uint32_t prog[5];
        std::memcpy(prog, dksh + programsOff + kProgHeaderSize * p, sizeof(prog));
        // The instructions end at the program's constant data, if it follows them, or at the first null control word.
        uint32_t end = codeSize;
        if (prog[4] && prog[3] > prog[1])
            end = std::min(end, prog[3]);
        // A graphics program starts with its 0x50-byte Maxwell header; a compute program (type 5) has none, and
        // skipping 0x50 bytes there would read its instructions as control words and rewrite them.
        const uint32_t header = prog[0] == 5 ? 0 : 0x50;
        for (uint32_t at = prog[1] + header; at + 32 <= end; at += 32)
        {
            uint64_t control;
            std::memcpy(&control, dksh + controlSize + at, sizeof(control));
            if (!control)
                break;
            uint64_t out = control;
            for (int k = 0; k < 3; ++k)
            {
                uint64_t c = (control >> (21 * k)) & 0x1FFFFF;
                uint64_t stall = c & 0xF;
                const bool barrier = ((c >> 5) & 7) != 7 || ((c >> 8) & 7) != 7;
                if (stall == 0)
                {
                    stall = 1;
                    c &= ~uint64_t(0x10); // the yield uam adds to a dual-issued pair
                }
                if (barrier && stall < 2)
                    stall = 2;
                c = (c & ~uint64_t(0xF)) | stall;
                out = (out & ~(uint64_t(0x1FFFFF) << (21 * k))) | (c << (21 * k));
            }
            if (out != control)
            {
                std::memcpy(dksh + controlSize + at, &out, sizeof(out));
                ++changed;
            }
        }
    }
    return changed;
}

// Copies a DKSH into the code pool. False when no code block could be made.
bool PlaceCode(const void *dksh, uint32_t size, DkMemBlock *block, uint32_t *offset)
{
    const uint32_t need = AlignUp(size, DK_SHADER_CODE_ALIGNMENT);
    if (s_codeBlocks.empty() || s_codeOffset + need > kCodeChunk)
    {
        DkMemBlock fresh = MakeBlock(need > kCodeChunk ? need : kCodeChunk,
                                     DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
        if (!fresh)
            return false;
        s_codeBlocks.push_back(fresh);
        s_codeOffset = 0;
    }
    *block = s_codeBlocks.back();
    *offset = s_codeOffset;
    std::memcpy(static_cast<uint8_t *>(dkMemBlockGetCpuAddr(*block)) + *offset, dksh, size);
    s_codeOffset += need;
    return true;
}

} // namespace

gb::Shader *CreateShader(Stage stage, uint64_t hash, const char *code, uint32_t size)
{
    Shader *sh = new Shader();
    sh->hash = hash;
    ReadAttrMask(stage, code, size, sh->attrMask);
    std::vector<uint8_t> dksh(code, code + size);
    const uint32_t rescheduled = UseMesaSchedule(dksh.data(), size);
    DkMemBlock block;
    uint32_t offset;
    if (!PlaceCode(dksh.data(), size, &block, &offset))
    {
        delete sh;
        return nullptr;
    }
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, block, offset);
    dkShaderInitialize(&sh->shader, &maker);
    sh->valid = dkShaderIsValid(&sh->shader);
    static int logged = 0;
    if (logged < 3)
    {
        ++logged;
        Log("shader %016llx: %u control words rescheduled to Mesa's rules", (unsigned long long)hash, rescheduled);
    }
    return sh;
}

void DestroyShader(gb::Shader *shader)
{
    delete static_cast<Shader *>(shader);
}

const gb::Pipeline *GetPipeline(const PipelineDesc &desc)
{
    static int dbg = 0;
    if (dbg < 8)
        Log("GetPipeline #%d (vs %p ps %p)", dbg++, (const void *)desc.vertex, (const void *)desc.pixel);
    const std::string_view key(reinterpret_cast<const char *>(&desc), sizeof(desc));
    const auto found = s_pipelines.find(key);
    if (found != s_pipelines.end() && found->second)
        return found->second->valid ? found->second : nullptr;
    Pipeline *&slot = found != s_pipelines.end() ? found->second : s_pipelines[std::string(key)];
    const Shader *vs = static_cast<const Shader *>(desc.vertex);
    const Shader *ps = static_cast<const Shader *>(desc.pixel);
    slot = new Pipeline();
    slot->vertex = vs;
    slot->pixel = ps;
    slot->valid = vs && ps && vs->valid && ps->valid;
    // Stages are compiled apart, so nothing links them: a pixel shader input the vertex shader does not write reads
    // whatever the SM's attribute storage holds (GL's linker would have turned it into a constant).
    if (slot->valid)
    {
        const uint64_t gap0 = ps->attrMask[0] & ~vs->attrMask[0], gap1 = ps->attrMask[1] & ~vs->attrMask[1];
        static std::unordered_set<std::string> s_gapLogged;
        if ((gap0 || gap1) && s_gapLogged.insert(std::to_string(vs->hash) + ":" + std::to_string(ps->hash)).second)
            Log("attribute gap: vs %016llx ps %016llx reads unwritten %016llx %016llx (vs writes %016llx %016llx)",
                (unsigned long long)vs->hash, (unsigned long long)ps->hash, (unsigned long long)gap1,
                (unsigned long long)gap0, (unsigned long long)vs->attrMask[1], (unsigned long long)vs->attrMask[0]);
    }

    // deko3d binds a dense array indexed by attribute location, and every slot in [0, attribCount) must be valid --
    // the shader reads the inputs at its own locations, which are sparse. Default the gaps to a valid fixed attribute
    // (not read from any vertex buffer) and overwrite the ones the layout actually uses.
    uint32_t streams = 0, maxLoc = 0;
    for (int i = 0; i < MAX_ATTRIBS; ++i)
    {
        slot->attribs[i].bufferId = 0;
        slot->attribs[i].isFixed = 1;
        slot->attribs[i].offset = 0;
        slot->attribs[i].size = DkVtxAttribSize_1x32;
        slot->attribs[i].type = DkVtxAttribType_Float;
        slot->attribs[i].isBgra = 0;
    }
    for (uint8_t i = 0; i < desc.attribCount && i < MAX_ATTRIBS; ++i)
    {
        const VertexAttrib &a = desc.attribs[i];
        if (a.location >= MAX_ATTRIBS)
            continue;
        DkVtxAttribSize size;
        DkVtxAttribType type;
        bool bgra;
        MapAttrib(a.type, &size, &type, &bgra);
        DkVtxAttribState &s = slot->attribs[a.location];
        s.bufferId = a.stream;
        s.isFixed = 0;
        s.offset = a.offset;
        s.size = size;
        s.type = type;
        s.isBgra = bgra ? 1 : 0;
        if (a.location + 1u > maxLoc)
            maxLoc = a.location + 1u;
        if (a.stream + 1u > streams)
            streams = a.stream + 1u;
    }
    slot->attribCount = maxLoc;
    slot->streamCount = streams;

    dkRasterizerStateDefaults(&slot->raster);
    slot->raster.cullMode = desc.raster.cull == Cull::Front ? DkFace_Front
                            : desc.raster.cull == Cull::Back ? DkFace_Back
                                                             : DkFace_None;
    slot->raster.polygonModeFront = slot->raster.polygonModeBack =
        desc.raster.fill == Fill::Wireframe ? DkPolygonMode_Line : DkPolygonMode_Fill;
    slot->raster.frontFace = DkFrontFace_CW; // D3D9: clockwise faces front (gfx_backend.h)
    if (desc.raster.depthBias != 0.0f || desc.raster.slopeScaledDepthBias != 0.0f)
    {
        // D3DRS_DEPTHBIAS is a depth offset; deko3d's constant factor, like glPolygonOffset's units, counts steps of
        // the depth format.
        slot->raster.depthBiasEnableMask = DkPolygonFlag_All;
        slot->biasConstant = desc.raster.depthBias * (desc.depthFormat == Format::D16 ? 65536.0f : 16777216.0f);
        slot->biasSlope = desc.raster.slopeScaledDepthBias;
    }

    dkColorStateDefaults(&slot->colorState);
    dkColorWriteStateDefaults(&slot->colorWrite);
    dkColorStateSetBlendEnable(&slot->colorState, 0, desc.blend.enable);
    dkColorWriteStateSetMask(&slot->colorWrite, 0, desc.blend.writeMask);
    dkBlendStateDefaults(&slot->blend);
    dkBlendStateSetOps(&slot->blend, MapBlendOp(desc.blend.opColor), MapBlendOp(desc.blend.opAlpha));
    dkBlendStateSetFactors(&slot->blend, MapFactor(desc.blend.srcColor), MapFactor(desc.blend.dstColor),
                           MapFactor(desc.blend.srcAlpha), MapFactor(desc.blend.dstAlpha));

    dkDepthStencilStateDefaults(&slot->depthStencil);
    slot->depthStencil.depthTestEnable = desc.depthStencil.depthTest;
    slot->depthStencil.depthWriteEnable = desc.depthStencil.depthWrite;
    slot->depthStencil.depthCompareOp = MapCompare(desc.depthStencil.depthFunc);
    slot->depthFunc = desc.depthStencil.depthFunc;
    slot->scissorTest = desc.raster.scissor;
    slot->depthStencil.stencilTestEnable = desc.depthStencil.stencil;
    slot->depthStencil.stencilFrontFailOp = MapStencil(desc.depthStencil.front.fail);
    slot->depthStencil.stencilFrontDepthFailOp = MapStencil(desc.depthStencil.front.depthFail);
    slot->depthStencil.stencilFrontPassOp = MapStencil(desc.depthStencil.front.pass);
    slot->depthStencil.stencilFrontCompareOp = MapCompare(desc.depthStencil.front.func);
    slot->depthStencil.stencilBackFailOp = MapStencil(desc.depthStencil.back.fail);
    slot->depthStencil.stencilBackDepthFailOp = MapStencil(desc.depthStencil.back.depthFail);
    slot->depthStencil.stencilBackPassOp = MapStencil(desc.depthStencil.back.pass);
    slot->depthStencil.stencilBackCompareOp = MapCompare(desc.depthStencil.back.func);
    slot->stencilReadMask = desc.depthStencil.readMask;
    slot->stencilWriteMask = desc.depthStencil.writeMask;
    return slot->valid ? slot : nullptr;
}

// ---- swapchain + frame

gb::Swapchain *CreateSwapchain(const SwapchainDesc &desc)
{
    Swapchain *s = new Swapchain();
    s->width = desc.width ? desc.width : 1280;
    s->height = desc.height ? desc.height : 720;

    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, s_device);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = s->width;
    lm.dimensions[1] = s->height;
    DkImageLayout fbLayout;
    dkImageLayoutInitialize(&fbLayout, &lm);
    const uint32_t fbSize = AlignUp(dkImageLayoutGetSize(&fbLayout), dkImageLayoutGetAlignment(&fbLayout));

    s->fbMem = MakeBlock(kFbCount * fbSize, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    const DkImage *images[kFbCount];
    for (unsigned i = 0; i < kFbCount; ++i)
    {
        dkImageInitialize(&s->fb[i], &fbLayout, s->fbMem, i * fbSize);
        images[i] = &s->fb[i];
    }

    DkSwapchainMaker scMaker;
    dkSwapchainMakerDefaults(&scMaker, s_device, nwindowGetDefault(), images, kFbCount);
    s->sc = dkSwapchainCreate(&scMaker);
    if (!s->sc)
    {
        Log("dkSwapchainCreate failed (nwindowGetDefault already owned?)");
        FreeBlock(s->fbMem);
        delete s;
        return nullptr;
    }

    for (unsigned i = 0; i < kFramesInFlight; ++i)
    {
        s->cmdMem[i] = MakeBlock(kCmdMemSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        DkCmdBufMaker cbMaker;
        dkCmdBufMakerDefaults(&cbMaker, s_device);
        s->cmds[i] = dkCmdBufCreate(&cbMaker);
    }
    s->cmd = s->cmds[0];
    s_timerMem = MakeBlock(kFramesInFlight * 32, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_timerCpu = static_cast<const volatile uint64_t *>(dkMemBlockGetCpuAddr(s_timerMem));
    s_timerGpu = dkMemBlockGetGpuAddr(s_timerMem);
    s_asrTimerMem = MakeBlock(kFramesInFlight * kAsrTimerCap * 32, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);

    // Uniform rings (bump per frame), one per frame slot.
    s_uboMem = MakeBlock(kFramesInFlight * kUboRingSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_uboCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(s_uboMem));
    s_uboGpu = dkMemBlockGetGpuAddr(s_uboMem);
    s_uboBuffer.gpu = s_uboGpu;
    s_uboBuffer.size = kFramesInFlight * kUboRingSize;

    // Upload staging for the frame being recorded, one ring per frame slot.
    s_frameStageMem =
        MakeBlock(kFramesInFlight * kFrameStageSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_frameStageCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(s_frameStageMem));
    s_frameStageGpu = dkMemBlockGetGpuAddr(s_frameStageMem);

    // Placeholder 1x1 texture (contents left as-is) + its image/sampler descriptors, bound to every slot for now.
    DkImageLayoutMaker dlm;
    dkImageLayoutMakerDefaults(&dlm, s_device);
    dlm.format = DkImageFormat_RGBA8_Unorm;
    dlm.dimensions[0] = 1;
    dlm.dimensions[1] = 1;
    DkImageLayout dLayout;
    dkImageLayoutInitialize(&dLayout, &dlm);
    s_dummyMem = MakeBlock(uint32_t(dkImageLayoutGetSize(&dLayout)),
                           DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    dkImageInitialize(&s_dummyImage, &dLayout, s_dummyMem, 0);
    // Fill the placeholder white+opaque (test): a black placeholder makes every textured sample black. White lets
    // lighting/vertex colour through so geometry is at least visible until per-material textures land.
    std::memset(dkMemBlockGetCpuAddr(s_dummyMem), 0xFF, uint32_t(dkImageLayoutGetSize(&dLayout)));

    // Descriptor pools. Id 0 = the white placeholder image + a default sampler; CreateTexture/GetSampler fill the
    // rest. Per draw, BindDraw turns each texture's id into a handle; BeginFrame binds the whole pools.
    s_imgPoolMem = MakeBlock(kImgPoolCap * sizeof(DkImageDescriptor),
                             DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_smpPoolMem = MakeBlock(kSmpPoolCap * sizeof(DkSamplerDescriptor),
                             DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_imgPoolCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(s_imgPoolMem));
    s_smpPoolCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(s_smpPoolMem));
    s_imgDescGpu = dkMemBlockGetGpuAddr(s_imgPoolMem);
    s_smpDescGpu = dkMemBlockGetGpuAddr(s_smpPoolMem);
    WriteImageDesc(0, &s_dummyImage);
    DkSampler dummySampler;
    dkSamplerDefaults(&dummySampler);
    dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(s_smpPoolCpu), &dummySampler);

    // Texture upload staging + its command buffer.
    s_stageMem = MakeBlock(kStageCap, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    s_stageCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(s_stageMem));
    s_stageGpu = dkMemBlockGetGpuAddr(s_stageMem);
    s_upCmdMem = MakeBlock(kUpCmdSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    DkCmdBufMaker upMaker;
    dkCmdBufMakerDefaults(&upMaker, s_device);
    s_upCmd = dkCmdBufCreate(&upMaker);
    dkCmdBufAddMemory(s_upCmd, s_upCmdMem, 0, kUpCmdSize); // once: dkCmdBufClear keeps the memory, only resets recording

    s_swapchain = s;
    Log("swapchain %ux%u, %u framebuffers, heap %.1f MB", s->width, s->height, kFbCount, HeapMB());
    return s;
}

void DestroySwapchain(gb::Swapchain *swapchain)
{
    Swapchain *s = static_cast<Swapchain *>(swapchain);
    if (!s)
        return;
    dkQueueWaitIdle(s_queue);
    for (unsigned i = 0; i < kFramesInFlight; ++i)
        if (s->cmds[i])
            dkCmdBufDestroy(s->cmds[i]);
    if (s->sc)
        dkSwapchainDestroy(s->sc);
    for (unsigned i = 0; i < kFramesInFlight; ++i)
        if (s->cmdMem[i])
            FreeBlock(s->cmdMem[i]);
    if (s->fbMem)
        FreeBlock(s->fbMem);
    if (s_swapchain == s)
        s_swapchain = nullptr;
    delete s;
}

void BeginPass(const PassDesc &desc)
{
    Swapchain *s = s_swapchain;
    if (!s)
        return;
    BeginFrame(s);
    if (s_dbgPass < 8)
        Log("BeginPass #%d: colors %d depth %d", s_dbgPass++, desc.colorCount, desc.depth ? 1 : 0);

    DkImageView colorViews[MAX_COLOR_TARGETS];
    const DkImageView *colorPtrs[MAX_COLOR_TARGETS];
    uint32_t colorCount = 0;
    s_passW = s_passH = 0;
    for (uint8_t i = 0; i < desc.colorCount; ++i)
    {
        Texture *t = static_cast<Texture *>(desc.color[i].texture);
        if (!t)
            continue;
        dkImageViewDefaults(&colorViews[colorCount], &t->image);
        colorPtrs[colorCount] = &colorViews[colorCount];
        ++colorCount;
        if (!s_passW)
            s_passW = t->desc.width, s_passH = t->desc.height;
    }
    DkImageView depthView;
    const DkImageView *depthPtr = nullptr;
    if (Texture *d = static_cast<Texture *>(desc.depth))
    {
        dkImageViewDefaults(&depthView, &d->image);
        depthPtr = &depthView;
        if (!s_passW)
            s_passW = d->desc.width, s_passH = d->desc.height;
    }
    s_passColors = colorCount;
    s_passDraws = 0;
    s_passColor0 = nullptr;
    for (uint8_t i = 0; i < desc.colorCount && !s_passColor0; ++i)
        s_passColor0 = static_cast<const Texture *>(desc.color[i].texture);
    if (s_frameTrace)
    {
        const Texture *c0 = static_cast<const Texture *>(desc.color[0].texture);
        Log("trace pass %d: %u color (fmt %d %ux%u) depth %d | clear color %d depth %d", s_passIdx, colorCount,
            c0 ? int(c0->desc.format) : -1, c0 ? c0->desc.width : 0, c0 ? c0->desc.height : 0, depthPtr ? 1 : 0,
            desc.colorCount && desc.color[0].load == LoadOp::Clear, depthPtr && desc.depthLoad == LoadOp::Clear);
    }
    const bool dbg = s_dbgPass <= 1;
    if (dbg)
        Log("  BeginPass: binding %u color + %s depth", colorCount, depthPtr ? "a" : "no");
    dkCmdBufBindRenderTargets(s->cmd, colorPtrs, colorCount, depthPtr);
    InvalidateBound();
    if (dbg)
        Log("  BeginPass: RT bound; setting viewport/scissor");

    // The pass's own attachment size (a shadow atlas can be larger than the screen): the load clears below cover it
    // whole, and each draw then sets its own viewport and scissor.
    const DkViewport viewport = {0.0f, 0.0f, float(s_passW), float(s_passH), 0.0f, 1.0f};
    const DkScissor scissor = {0, 0, s_passW, s_passH};
    dkCmdBufSetViewports(s->cmd, 0, &viewport, 1);
    dkCmdBufSetScissors(s->cmd, 0, &scissor, 1);
    if (dbg)
        Log("  BeginPass: viewport set; clearing");

    for (uint8_t i = 0, target = 0; i < desc.colorCount; ++i)
    {
        if (!desc.color[i].texture)
            continue;
        if (desc.color[i].load == LoadOp::Clear)
            dkCmdBufClearColorFloat(s->cmd, target, DkColorMask_RGBA, desc.color[i].clear[0], desc.color[i].clear[1],
                                    desc.color[i].clear[2], desc.color[i].clear[3]);
        ++target;
    }
    if (depthPtr && (desc.depthLoad == LoadOp::Clear || desc.stencilLoad == LoadOp::Clear))
        dkCmdBufClearDepthStencil(s->cmd, desc.depthLoad == LoadOp::Clear, desc.clearDepth,
                                  desc.stencilLoad == LoadOp::Clear ? 0xFF : 0x00, desc.clearStencil);
    if (dbg)
        Log("  BeginPass: done");
}

void EndPass()
{
    Swapchain *s = s_swapchain;
    if (s_frameTrace)
        Log("trace pass %d end: %d draws", s_passIdx, s_passDraws);
    const Texture *c = s_passColor0;
    // The screen-shaped passes (scene and post-processing chain), not the shadow maps.
    // The screen-sized passes at the start of the frame, where the lit pass is (2, or 4 after two shadow passes).
    const bool capPass = c && s_passIdx <= 6 && c->desc.width >= 640 && c->desc.width * 9 == c->desc.height * 16;
    const bool rgba8 = c && (c->dkFormat == DkImageFormat_RGBA8_Unorm || c->dkFormat == DkImageFormat_BGRA8_Unorm ||
                             c->dkFormat == DkImageFormat_BGRX8_Unorm);
    const bool rgba16 = c && c->dkFormat == DkImageFormat_RGBA16_Unorm;
    if (s_frameTrace && capPass && c && s && s->recording && (rgba8 || rgba16))
    {
        const uint32_t bpp = rgba16 ? 8 : 4;
        const uint32_t bytes = uint32_t(c->desc.width) * c->desc.height * bpp;
        if (!s_passCapMem)
            s_passCapMem = MakeBlock(kPassCapSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        if (s_passCapMem && s_passCapNext + bytes <= kPassCapSize)
        {
            dkCmdBufBarrier(s->cmd, DkBarrier_Fragments, 0);
            DkImageView v;
            dkImageViewDefaults(&v, &c->image);
            const DkImageRect r = {0, 0, 0, c->desc.width, c->desc.height, 1};
            const DkCopyBuf dst = {dkMemBlockGetGpuAddr(s_passCapMem) + s_passCapNext, 0, 0};
            dkCmdBufCopyImageToBuffer(s->cmd, &v, &r, &dst, 0);
            s_passCaps.push_back({s_passCapNext, c->desc.width, c->desc.height, bpp, s_passIdx,
                                  c->dkFormat == DkImageFormat_BGRA8_Unorm || c->dkFormat == DkImageFormat_BGRX8_Unorm});
            s_passCapNext += AlignUp(bytes, DK_MEMBLOCK_ALIGNMENT);
        }
    }
    ++s_passIdx;
    // A later pass may sample what this one rendered (the bloom chain, the composite): order the fragments and drop
    // the texture cache's stale lines, as deko3d's deferred-shading example does before reading its G-buffer.
    if (s && s->recording)
        dkCmdBufBarrier(s->cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
}

void Clear(const Rect *rects, uint32_t count, bool color, bool depth, bool stencil, const float rgba[4],
           float depthValue, uint8_t stencilValue)
{
    Swapchain *s = s_swapchain;
    if (!s || !s->recording)
        return;
    if (s_frameTrace)
        Log("trace   clear: %u rects%s color %d depth %d stencil %d rgba %.2f %.2f %.2f %.2f", count,
            count ? "" : " (whole)", color, depth, stencil, rgba[0], rgba[1], rgba[2], rgba[3]);
    // Only these rects, whatever the last draw's scissor was: each rect (or the whole attachment, with none) becomes
    // the scissor that clips the clear. The next draw sets its own scissor again.
    InvalidateBound();
    const Rect whole = {0, 0, s_passW, s_passH};
    const uint32_t n = count ? count : 1;
    for (uint32_t r = 0; r < n; ++r)
    {
        const Rect &rc = count ? rects[r] : whole;
        const int32_t x0 = rc.x < 0 ? 0 : rc.x, y0 = rc.y < 0 ? 0 : rc.y;
        const int32_t x1 = rc.x + int32_t(rc.width), y1 = rc.y + int32_t(rc.height);
        if (x1 <= x0 || y1 <= y0)
            continue;
        const DkScissor sc = {uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)};
        dkCmdBufSetScissors(s->cmd, 0, &sc, 1);
        if (color)
            for (uint32_t t = 0; t < s_passColors; ++t)
                dkCmdBufClearColorFloat(s->cmd, t, DkColorMask_RGBA, rgba[0], rgba[1], rgba[2], rgba[3]);
        if (depth || stencil)
            dkCmdBufClearDepthStencil(s->cmd, depth, depthValue, stencil ? 0xFF : 0x00, stencilValue);
    }
}

UniformSlice AllocUniforms(const void *data, uint32_t size)
{
    static int dbg = 0;
    if (dbg < 8)
        Log("AllocUniforms #%d size %u", dbg++, size);
    if (!s_uboMem || s_uboNext + AlignUp(size, DK_UNIFORM_BUF_ALIGNMENT) > kUboRingSize)
    {
        ++s_uboOverflows;
        return {};
    }
    const uint32_t offset = s_uboBase + s_uboNext;
    std::memcpy(s_uboCpu + offset, data, size);
    s_uboNext += AlignUp(size, DK_UNIFORM_BUF_ALIGNMENT);
    return {&s_uboBuffer, offset, size};
}

namespace
{
void BindDraw(const DrawState &state)
{
    static int dbgn = 0;
    const bool dbg = dbgn++ < 2;
    Swapchain *s = s_swapchain;
    const Pipeline *p = static_cast<const Pipeline *>(state.pipeline);
    DkCmdBuf cmd = s->cmd;
    if (s_frameTrace && s_passDraws == 1)
        Log("trace   first draw: depth test %d write %d func %d | blend %d mask 0x%x | cull %d | stencil %d | "
            "vp %.0f,%.0f %.0fx%.0f z %.2f-%.2f",
            int(p->depthStencil.depthTestEnable), int(p->depthStencil.depthWriteEnable), int(p->depthFunc),
            int(p->colorState.blendEnableMask & 1), unsigned(p->colorWrite.masks & 0xF), int(p->raster.cullMode),
            int(p->depthStencil.stencilTestEnable), state.viewport.x, state.viewport.y, state.viewport.width,
            state.viewport.height, state.viewport.minDepth, state.viewport.maxDepth);
    if (s_frameTrace && s_passDraws <= 12)
        for (int i = 0; i < MAX_TEXTURES; ++i)
            if (const Texture *t = static_cast<const Texture *>(state.textures[i].texture))
            {
                const Sampler *sm = static_cast<const Sampler *>(state.textures[i].sampler);
                const bool rt = t->desc.usage == Usage::RenderTarget || t->desc.usage == Usage::DepthStencil;
                Log("trace     d%d tex %d: id %d type %d %ux%u L%u fmt %d %s%s smp %d", s_passDraws, i, t->descId,
                    int(t->desc.type), t->desc.width, t->desc.height, unsigned(t->desc.levels),
                    int(t->desc.format), rt ? "RT" : "tex",
                    t->uploaded ? "" : " NOT-UPLOADED", sm ? sm->descId : -1);
            }

    // Only what differs from the last draw is sent (s_bound): each bind is GPU work too, and the profile showed the
    // GPU's frame time climbing with the draw count (Call of the Dead, 720p: ~14 ms at 250 draws, ~30 ms at 6 300).
    BoundState &b = s_bound;
    if (!b.valid)
    {
        b = BoundState();
        b.valid = true;
    }
    if (b.vertex != p->vertex || b.pixel != p->pixel)
    {
        const DkShader *shaders[2] = {&p->vertex->shader, &p->pixel->shader};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
        b.vertex = p->vertex;
        b.pixel = p->pixel;
        ++s_shaderBinds;
    }
    if (dbg)
        Log("    BindDraw: shaders bound (attribs %u streams %u)", p->attribCount, p->streamCount);
    if (Changed(&b.raster, &p->raster, &b.rasterSet))
        dkCmdBufBindRasterizerState(cmd, &p->raster);
    if (p->raster.depthBiasEnableMask && (!b.biasSet || b.biasConstant != p->biasConstant || b.biasSlope != p->biasSlope))
    {
        dkCmdBufSetDepthBias(cmd, p->biasConstant, 0.0f, p->biasSlope);
        b.biasSet = true;
        b.biasConstant = p->biasConstant;
        b.biasSlope = p->biasSlope;
    }
    if (Changed(&b.colorState, &p->colorState, &b.colorStateSet))
        dkCmdBufBindColorState(cmd, &p->colorState);
    if (Changed(&b.colorWrite, &p->colorWrite, &b.colorWriteSet))
        dkCmdBufBindColorWriteState(cmd, &p->colorWrite);
    if (Changed(&b.depthStencil, &p->depthStencil, &b.depthStencilSet))
        dkCmdBufBindDepthStencilState(cmd, &p->depthStencil);
    if (Changed(&b.blend, &p->blend, &b.blendSet))
        dkCmdBufBindBlendState(cmd, 0, &p->blend);
    if (b.attribCount != p->attribCount ||
        std::memcmp(b.attribs, p->attribs, sizeof(DkVtxAttribState) * p->attribCount))
    {
        dkCmdBufBindVtxAttribState(cmd, p->attribs, p->attribCount);
        b.attribCount = p->attribCount;
        std::memcpy(b.attribs, p->attribs, sizeof(DkVtxAttribState) * p->attribCount);
    }

    const uint32_t streams = p->streamCount < MAX_STREAMS ? p->streamCount : MAX_STREAMS;
    DkVtxBufferState vbs[MAX_STREAMS] = {};
    for (uint32_t i = 0; i < streams; ++i)
        vbs[i].stride = state.vertices[i].stride;
    if (b.streamCount != p->streamCount || std::memcmp(b.vbs, vbs, sizeof(vbs)))
    {
        dkCmdBufBindVtxBufferState(cmd, vbs, p->streamCount);
        b.streamCount = p->streamCount;
        std::memcpy(b.vbs, vbs, sizeof(vbs));
    }
    for (uint32_t i = 0; i < streams; ++i)
    {
        const Buffer *vb = static_cast<const Buffer *>(state.vertices[i].buffer);
        if (vb)
        {
            const DkGpuAddr addr = vb->gpu + state.vertices[i].offset;
            const uint32_t size = vb->size - state.vertices[i].offset;
            if (b.vbAddr[i] != addr || b.vbSize[i] != size)
            {
                dkCmdBufBindVtxBuffer(cmd, i, addr, size);
                b.vbAddr[i] = addr;
                b.vbSize[i] = size;
            }
            MarkRead(vb);
        }
    }
    if (dbg)
        Log("    BindDraw: vtx bound; binding UBOs");

    if (const Buffer *vc = static_cast<const Buffer *>(state.vertexConstants.buffer))
    {
        const DkGpuAddr addr = vc->gpu + state.vertexConstants.offset;
        const uint32_t size = AlignUp(state.vertexConstants.size, DK_UNIFORM_BUF_ALIGNMENT);
        if (b.vsUbo != addr || b.vsUboSize != size)
        {
            dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, addr, size);
            b.vsUbo = addr;
            b.vsUboSize = size;
        }
    }
    if (const Buffer *pc = static_cast<const Buffer *>(state.pixelConstants.buffer))
    {
        const DkGpuAddr addr = pc->gpu + state.pixelConstants.offset;
        const uint32_t size = AlignUp(state.pixelConstants.size, DK_UNIFORM_BUF_ALIGNMENT);
        if (b.psUbo != addr || b.psUboSize != size)
        {
            dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, addr, size);
            b.psUbo = addr;
            b.psUboSize = size;
        }
    }

    if (dbg)
        Log("    BindDraw: UBOs bound; binding textures");
    // Each slot's texture+sampler by their pool ids; a null slot falls back to the white placeholder (id 0, 0).
    DkResHandle handles[MAX_TEXTURES];
    for (int i = 0; i < MAX_TEXTURES; ++i)
    {
        const Texture *tex = static_cast<const Texture *>(state.textures[i].texture);
        const Sampler *smp = static_cast<const Sampler *>(state.textures[i].sampler);
        handles[i] = dkMakeTextureHandle(tex ? tex->descId : 0, smp ? smp->descId : 0);
    }
    if (!b.texturesSet || std::memcmp(b.textures, handles, sizeof(handles)))
    {
        dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, handles, MAX_TEXTURES);
        std::memcpy(b.textures, handles, sizeof(handles));
        b.texturesSet = true;
    }
    if (dbg)
        Log("    BindDraw: textures bound; viewport/scissor");

    const DkViewport vp = {state.viewport.x,        state.viewport.y,        state.viewport.width,
                           state.viewport.height,   state.viewport.minDepth, state.viewport.maxDepth};
    if (Changed(&b.viewport, &vp, &b.viewportSet))
        dkCmdBufSetViewports(cmd, 0, &vp, 1);
    // deko3d always scissors. With the pipeline's scissor test off the rect means nothing (the frontend fills it
    // from D3D9's scissor rect regardless, which an earlier clipped draw may have left small), so cover the pass.
    const DkScissor sc = p->scissorTest ? DkScissor{uint32_t(state.scissor.x < 0 ? 0 : state.scissor.x),
                                                    uint32_t(state.scissor.y < 0 ? 0 : state.scissor.y),
                                                    state.scissor.width, state.scissor.height}
                                        : DkScissor{0, 0, s_passW, s_passH};
    if (Changed(&b.scissor, &sc, &b.scissorSet))
        dkCmdBufSetScissors(cmd, 0, &sc, 1);
    if (p->depthStencil.stencilTestEnable &&
        (!b.stencilSet || b.stencilWrite != p->stencilWriteMask || b.stencilRef != state.stencilRef ||
         b.stencilRead != p->stencilReadMask))
    {
        dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, p->stencilWriteMask, state.stencilRef, p->stencilReadMask);
        b.stencilSet = true;
        b.stencilWrite = p->stencilWriteMask;
        b.stencilRef = state.stencilRef;
        b.stencilRead = p->stencilReadMask;
    }
    if (!b.blendConstSet || std::memcmp(b.blendConst, state.blendConstant, sizeof(b.blendConst)))
    {
        dkCmdBufSetBlendConst(cmd, state.blendConstant[0], state.blendConstant[1], state.blendConstant[2],
                              state.blendConstant[3]);
        std::memcpy(b.blendConst, state.blendConstant, sizeof(b.blendConst));
        b.blendConstSet = true;
    }
    if (dbg)
        Log("    BindDraw: done");
}
} // namespace

void Draw(const DrawState &state, Primitive primitive, uint32_t vertexCount, uint32_t firstVertex)
{
    Swapchain *s = s_swapchain;
    if (!s || !state.pipeline)
        return;
    BeginFrame(s);
    ++s_passDraws;
    if (s_dbgDraw < 8)
        Log("Draw #%d: verts %u", s_dbgDraw++, vertexCount);
    BindDraw(state);
    dkCmdBufDraw(s->cmd, MapPrimitive(primitive), vertexCount, 1, firstVertex, 0);
    if (s_frameTrace && (s_passIdx == 4 || s_passIdx >= 23))
    {
        const Buffer *vb = static_cast<const Buffer *>(state.vertices[0].buffer);
        Log("trace draw p%d (non-indexed): vb %p st %u/%u off %u stride %u | n %u first %u", s_passIdx, (void *)vb,
            vb ? vb->cur : 0, vb ? uint32_t(vb->stores.size()) : 0, state.vertices[0].offset,
            state.vertices[0].stride, vertexCount, firstVertex);
    }
}

void DrawIndexed(const DrawState &state, Primitive primitive, uint32_t indexCount, uint32_t firstIndex,
                 int32_t baseVertex)
{
    Swapchain *s = s_swapchain;
    if (!s || !state.pipeline || !state.indices)
        return;
    BeginFrame(s);
    ++s_passDraws;
    if (s_drawTotal < 8 || (s_drawTotal % 20000) == 0)
        Log("DrawIndexed #%d: indices %u firstIndex %u", s_drawTotal, indexCount, firstIndex);
    ++s_drawTotal;
    BindDraw(state);
    const Buffer *ib = static_cast<const Buffer *>(state.indices);
    const DkIdxFormat idx = ib->type == BufferType::Index32 ? DkIdxFormat_Uint32 : DkIdxFormat_Uint16;
    if (s_bound.idxAddr != ib->gpu || s_bound.idxFormat != idx)
    {
        dkCmdBufBindIdxBuffer(s->cmd, idx, ib->gpu);
        s_bound.idxAddr = ib->gpu;
        s_bound.idxFormat = idx;
    }
    MarkRead(ib);
    if (s_frameTrace && (s_passIdx == 4 || s_passIdx >= 23))
    {
        const Buffer *vb = static_cast<const Buffer *>(state.vertices[0].buffer);
        Log("trace draw p%d: vb %p st %u/%u off %u stride %u | ib %p st %u/%u | n %u first %u base %d | sc %d %d,%d "
            "%ux%u",
            s_passIdx, (void *)vb, vb ? vb->cur : 0, vb ? uint32_t(vb->stores.size()) : 0, state.vertices[0].offset,
            state.vertices[0].stride, (void *)ib, ib->cur, uint32_t(ib->stores.size()), indexCount, firstIndex,
            baseVertex, int(static_cast<const Pipeline *>(state.pipeline)->scissorTest), state.scissor.x,
            state.scissor.y, state.scissor.width, state.scissor.height);
        if (s_passIdx >= 23 && vb && !vb->stores.empty() && !ib->stores.empty() && ib->type != BufferType::Index32)
        {
            const Pipeline *pl = static_cast<const Pipeline *>(state.pipeline);
            for (uint32_t a = 0; a < pl->attribCount; ++a)
            {
                const DkVtxAttribState &at = pl->attribs[a];
                Log("trace   attr %u: buf %u fixed %u off %u size %u type %u bgra %u", a, at.bufferId, at.isFixed,
                    at.offset, at.size, at.type, at.isBgra);
            }
            const uint16_t *ix = reinterpret_cast<const uint16_t *>(ib->stores[ib->cur].cpu) + firstIndex;
            for (int k = 0; k < 2 && (size_t(firstIndex) + k + 1) * 2 <= ib->size; ++k)
            {
                const size_t at = state.vertices[0].offset + size_t(int32_t(ix[k]) + baseVertex) * state.vertices[0].stride;
                if (at + 32 > vb->size)
                    break;
                const uint8_t *v = vb->stores[vb->cur].cpu + at;
                const float *f = reinterpret_cast<const float *>(v);
                const uint32_t *u = reinterpret_cast<const uint32_t *>(v);
                Log("trace   idx %u vtx: %.1f %.1f %.3f | %08x %08x %08x %08x %08x", ix[k], f[0], f[1], f[2], u[3],
                    u[4], u[5], u[6], u[7]);
            }
        }
    }
    dkCmdBufDrawIndexed(s->cmd, MapPrimitive(primitive), indexCount, 1, firstIndex, baseVertex, 0);
}

void Present(gb::Swapchain *swapchain, gb::Texture *image)
{
    Swapchain *s = static_cast<Swapchain *>(swapchain);
    if (!s || !s->sc)
        return;
    BeginFrame(s);
    static uint64_t firstNs = 0;
    const uint64_t nowNs = armTicksToNs(armGetSystemTick());
    if (!firstNs)
        firstNs = nowNs;
    const uint32_t secs = uint32_t((nowNs - firstNs) / 1000000000ull);
    if (s_dbgPresent < 8 || (s_dbgPresent % 16) == 0)
    {
        Log("Present #%d at %us: %d draws total so far, %u buffer renames, %u blocks (%.1f MB), heap %.1f MB, "
            "uploads %u in frame %u batched, %u shader binds",
            s_dbgPresent, secs, s_drawTotal, s_renames, s_blocksLive, double(s_blockBytes) / double(1 << 20), HeapMB(),
            s_inFrameUploads, s_syncUploads, s_shaderBinds);
        if (s_gpuFrames || s_waitFrames)
            Log("gpu %.1f ms avg %.1f max over %u frames; cpu waited for the gpu %.1f ms avg %.1f max; "
                "%u upload batches",
                s_gpuFrames ? double(s_gpuNsSum) / s_gpuFrames / 1e6 : 0.0, double(s_gpuNsMax) / 1e6, s_gpuFrames,
                s_waitFrames ? double(s_waitNsSum) / s_waitFrames / 1e6 : 0.0, double(s_waitNsMax) / 1e6, s_upFlushes);
        s_gpuNsSum = s_gpuNsMax = s_waitNsSum = s_waitNsMax = 0;
        s_gpuFrames = s_waitFrames = 0;
        if (s_asrTimedFrames)
        {
            static const char *const kKindNames[kAsrKindCount] = {
                "depth clip", "reconstruct depth", "lock", "accumulate", "accumulate+sharpen", "rcas",
                "luma pyramid", "generate reactive", "clears", "copies"};
            double totalMs = 0;
            std::string passes;
            for (uint32_t k = 0; k < kAsrKindCount; ++k)
                if (s_asrKindJobs[k])
                {
                    const double ms = double(s_asrKindNs[k]) / s_asrTimedFrames / 1e6;
                    totalMs += ms;
                    char part[64];
                    snprintf(part, sizeof(part), "%s %.2f", kKindNames[k], ms);
                    passes += (passes.empty() ? "" : ", ") + std::string(part);
                }
            Log("asr gpu %.2f ms a frame over %u frames: %s", totalMs, s_asrTimedFrames, passes.c_str());
            std::fill(std::begin(s_asrKindNs), std::end(s_asrKindNs), 0);
            std::fill(std::begin(s_asrKindJobs), std::end(s_asrKindJobs), 0);
            s_asrTimedFrames = 0;
        }
    }
    if (s_uboOverflows)
    {
        static unsigned logged = 0;
        if (logged < 16 || logged % 256 == 0)
            Log("uniform ring full: %u draws of this frame lost their constants", s_uboOverflows);
        ++logged;
        s_uboOverflows = 0;
    }
    ++s_dbgPresent;
    // Debug: trace every pass of one world frame (armed here, so it covers the next frame from its first pass).
    if (s_frameTrace)
    {
        Log("trace frame end (%d passes, %s)", s_passIdx, s_traceWhat);
        s_frameTrace = false;
        s_passCapPending = !s_passCaps.empty();
    }
    else if (s_debugCaptures && s_traceIdx < sizeof(kTraces) / sizeof(kTraces[0]) && secs >= kTraces[s_traceIdx].at)
    {
        s_frameTrace = true;
        s_passIdx = 0;
        s_traceWhat = kTraces[s_traceIdx].what;
        Log("trace frame begin (%s)", s_traceWhat);
        ++s_traceIdx;
    }
    Texture *src = static_cast<Texture *>(image);
    const int slot = dkQueueAcquireImage(s_queue, s->sc);
    if (src)
    {
        dkCmdBufBarrier(s->cmd, DkBarrier_Fragments, 0);
        DkImageView srcView, dstView;
        dkImageViewDefaults(&srcView, &src->image);
        dkImageViewDefaults(&dstView, &s->fb[slot]);
        const DkImageRect srcRect = {0, 0, 0, src->desc.width, src->desc.height, 1};
        const DkImageRect dstRect = {0, 0, 0, s->width, s->height, 1};
        dkCmdBufBlitImage(s->cmd, &srcView, &srcRect, &dstView, &dstRect, DkBlitFlag_FilterLinear, 0);

        // Debug: dump the presented image at a few cumulative-draw milestones, to see each render stage offline.
        if (s_debugCaptures && s_dumpIdx < sizeof(kDumpAt) / sizeof(kDumpAt[0]) && secs >= kDumpAt[s_dumpIdx] &&
            !s_dumpPending)
        {
            s_dumpLabel = kDumpAt[s_dumpIdx];
            ++s_dumpIdx;
            s_dumpW = src->desc.width;
            s_dumpH = src->desc.height;
            s_dumpBgra = src->dkFormat == DkImageFormat_BGRA8_Unorm || src->dkFormat == DkImageFormat_BGRX8_Unorm;
            Log("dump: at %u s (%d draws), image %ux%u format %d", s_dumpLabel, s_drawTotal, s_dumpW, s_dumpH,
                int(src->desc.format));
            if (!s_dumpMem)
                s_dumpMem = MakeBlock(s_dumpW * s_dumpH * 4, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
            const DkCopyBuf dst = {dkMemBlockGetGpuAddr(s_dumpMem), 0, 0};
            dkCmdBufCopyImageToBuffer(s->cmd, &srcView, &srcRect, &dst, 0);
            s_dumpPending = true;
        }
    }
    if (s_timerGpu)
        dkCmdBufReportCounter(s->cmd, DkCounter_Timestamp, s_timerGpu + s->slot * 32 + 16);
    FlushUploads(); // a batch recorded while this frame was: it goes first, as the frame may sample its textures
    const DkCmdList list = dkCmdBufFinishList(s->cmd);
    dkQueueSubmitCommands(s_queue, list);
    dkQueueSignalFence(s_queue, &s->fences[s->slot], true);
    dkQueuePresentImage(s_queue, s->sc, slot);
    s->submitted[s->slot] = true;
    s->recording = false;

    if (s_dumpPending)
    {
        s_dumpPending = false;
        if (dkFenceWait(&s->fences[s->slot], 2000000000) == DkResult_Success && s_dumpMem)
        {
            char path[64];
            snprintf(path, sizeof(path), "frame at %u s", s_dumpLabel);
            const uint8_t *px = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(s_dumpMem));
            LogImage(path, px, s_dumpW, s_dumpH, s_dumpBgra);
            // The HUD's corners at full resolution.
            if (s_dumpW >= 960 && s_dumpH >= 200)
            {
                snprintf(path, sizeof(path), "frame at %u s bottom left", s_dumpLabel);
                LogImage(path, px, s_dumpW, s_dumpH, s_dumpBgra, 4, 1, 0, s_dumpH - 200, 480, 200);
                snprintf(path, sizeof(path), "frame at %u s bottom right", s_dumpLabel);
                LogImage(path, px, s_dumpW, s_dumpH, s_dumpBgra, 4, 1, s_dumpW - 480, s_dumpH - 200, 480, 200);
                snprintf(path, sizeof(path), "frame at %u s top right", s_dumpLabel); // the FPS and battery counter
                LogImage(path, px, s_dumpW, s_dumpH, s_dumpBgra, 4, 1, s_dumpW - 320, 0, 320, 48);
                snprintf(path, sizeof(path), "frame at %u s centre", s_dumpLabel);
                LogImage(path, px, s_dumpW, s_dumpH, s_dumpBgra, 4, 1, s_dumpW * 3 / 8, s_dumpH * 3 / 8, s_dumpW / 4,
                         s_dumpH / 4);
            }
        }
        else
            Log("dump: fence wait failed, no PPM");
    }

    if (s_passCapPending)
    {
        s_passCapPending = false;
        if (dkFenceWait(&s->fences[s->slot], 2000000000) == DkResult_Success && s_passCapMem)
        {
            const uint8_t *base = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(s_passCapMem));
            for (const PassCap &pc : s_passCaps)
            {
                char path[64];
                snprintf(path, sizeof(path), "pass %02d %s", pc.pass, s_traceWhat);
                LogImage(path, base + pc.offset, pc.w, pc.h, pc.bgra, pc.bpp, 1, pc.w * 3 / 8, pc.h * 3 / 8, pc.w / 4,
                         pc.h / 4);
            }
        }
        else
            Log("trace: fence wait failed, no pass PPMs");
        s_passCaps.clear();
        s_passCapNext = 0;
    }
    if (!s_asrProbes.empty() && !s_frameTrace)
    {
        if (dkFenceWait(&s->fences[s->slot], 2000000000) == DkResult_Success)
        {
            const uint8_t *base = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(s_asrProbeMem));
            for (const AsrProbe &p : s_asrProbes)
            {
                char hex[40];
                for (int b = 0; b < 16; ++b)
                    snprintf(hex + 2 * b, 3, "%02x", base[p.offset + b]);
                Log("asr probe %-36s fmt %3d centre %s", p.name[0] ? p.name : "(unnamed)", int(p.format), hex);
            }
        }
        else
            Log("asr probe: fence wait failed");
        s_asrProbes.clear();
    }
}

void WaitIdle()
{
    static int n = 0;
    if (n < 8)
        Log("WaitIdle #%d enter", n++);
    if (!s_queue)
        return;
    FlushUploads();
    if (!WaitQueue("WaitIdle"))
        return;
    // Everything submitted has run. Unless a frame is being recorded (its commands may reference memory freed during
    // it), the memory waiting for the GPU can go now.
    if (!(s_swapchain && s_swapchain->recording))
    {
        s_completedSerial = s_frameSerial;
        ReleaseCompleted(true);
    }
}

// ---- copies; readback, gamma and resize are not implemented yet.

// D3D9 StretchRect: the engine resolves the rendered scene into the textures its post-processing samples this way,
// so without it every post pass reads an empty texture and the frame comes out black. Recorded in the frame's
// command buffer, in order with the passes around it.
void Blit(gb::Texture *srcHandle, uint8_t srcLevel, uint8_t srcLayer, const Rect &srcRect, gb::Texture *dstHandle,
          uint8_t dstLevel, uint8_t dstLayer, const Rect &dstRect, Filter filter)
{
    Swapchain *s = s_swapchain;
    Texture *src = static_cast<Texture *>(srcHandle), *dst = static_cast<Texture *>(dstHandle);
    if (!s || !src || !dst)
        return;
    BeginFrame(s);
    if (s_frameTrace)
        Log("trace blit: fmt %d %ux%u (%d,%d %ux%u) -> fmt %d %ux%u (%d,%d %ux%u)", int(src->desc.format),
            src->desc.width, src->desc.height, srcRect.x, srcRect.y, srcRect.width, srcRect.height,
            int(dst->desc.format), dst->desc.width, dst->desc.height, dstRect.x, dstRect.y, dstRect.width,
            dstRect.height);
    DkImageView srcView, dstView;
    dkImageViewDefaults(&srcView, &src->image);
    srcView.mipLevelOffset = srcLevel;
    srcView.layerOffset = srcLayer;
    dkImageViewDefaults(&dstView, &dst->image);
    dstView.mipLevelOffset = dstLevel;
    dstView.layerOffset = dstLayer;
    const DkImageRect from = {uint32_t(srcRect.x), uint32_t(srcRect.y), 0, srcRect.width, srcRect.height, 1};
    const DkImageRect to = {uint32_t(dstRect.x), uint32_t(dstRect.y), 0, dstRect.width, dstRect.height, 1};
    // The source was just rendered and the destination is sampled next: finish the rendering before the copy, and
    // the copy before anything reads the destination, dropping the texture cache's stale lines.
    dkCmdBufBarrier(s->cmd, DkBarrier_Full, 0);
    // Depth copies only between equal formats and sizes (contract); a same-size same-format colour copy needs no
    // filtering either. Anything else scales and converts on the 2D engine.
    if (IsDepthFormat(src->desc.format) ||
        (from.width == to.width && from.height == to.height && src->dkFormat == dst->dkFormat))
        dkCmdBufCopyImage(s->cmd, &srcView, &from, &dstView, &to, 0);
    else
        dkCmdBufBlitImage(s->cmd, &srcView, &from, &dstView, &to,
                          filter == Filter::Linear ? DkBlitFlag_FilterLinear : DkBlitFlag_FilterNearest, 0);
    // A depth buffer written by a copy no longer matches what Zcull recorded for it.
    dkCmdBufBarrier(s->cmd, DkBarrier_Full,
                    DkInvalidateFlags_Image | (IsDepthFormat(dst->desc.format) ? DkInvalidateFlags_Zcull : 0u));
    InvalidateBound();
}
void ReadTexture(gb::Texture *, uint8_t, uint8_t, const Box &, void *, uint32_t) {}

// ---- Arm ASR (TemporalUpscale; docs/VULKAN.md, step 6, item 4)
//
// Arm's FSR2 component drives the upscale through an FfxmInterface, the 15 callbacks Arm's Vulkan backend has in
// third_party/arm_asr/src/backends/vk/ffxm_vk.cpp. This is the same interface on deko3d. The shaders are the GL GLSL
// tools/asr/make_asr_gl.py made from ASR's passes, compiled to DKSH by the build (asr_dksh.h), and asr_table.h says
// which deko3d slot each of their resources takes. The jobs are recorded into the frame's command buffer, a full
// barrier after each: ASR's passes read what the previous one wrote, and its resource states are not tracked.
namespace
{
struct AsrCode
{
    const unsigned char *data;
    uint32_t size;
};
#define BO1_ASR_CODE(i) {asr::kDkshAsrS##i, uint32_t(sizeof(asr::kDkshAsrS##i))},
const AsrCode kAsrCode[] = {BO1_ASR_DKSH_LIST(BO1_ASR_CODE)};
#undef BO1_ASR_CODE
constexpr size_t kAsrShaderCount = sizeof(asr::kShaders) / sizeof(asr::kShaders[0]);
static_assert(sizeof(kAsrCode) / sizeof(kAsrCode[0]) == kAsrShaderCount, "asr_table.h and asr_dksh.h disagree");

// The vertex shader every fragment pass draws its full-screen triangle with: the permutation of pass 255.
uint16_t AsrVertexShader()
{
    for (const asr::Permutation &p : asr::kPermutations)
        if (p.pass == 255)
            return p.shader;
    return uint16_t(kAsrShaderCount);
}

DkShader s_asrShaders[kAsrShaderCount];
uint8_t s_asrShaderState[kAsrShaderCount]; // 0 not made yet, 1 valid, 2 failed

const DkShader *AsrShader(uint16_t index)
{
    if (index >= kAsrShaderCount)
        return nullptr;
    if (!s_asrShaderState[index])
    {
        std::vector<uint8_t> dksh(kAsrCode[index].data, kAsrCode[index].data + kAsrCode[index].size);
        UseMesaSchedule(dksh.data(), uint32_t(dksh.size())); // uam's dual issue miscomputes on the console
        DkMemBlock block;
        uint32_t offset;
        s_asrShaderState[index] = 2;
        if (PlaceCode(dksh.data(), uint32_t(dksh.size()), &block, &offset))
        {
            DkShaderMaker maker;
            dkShaderMakerDefaults(&maker, block, offset);
            dkShaderInitialize(&s_asrShaders[index], &maker);
            if (dkShaderIsValid(&s_asrShaders[index]))
                s_asrShaderState[index] = 1;
        }
        if (s_asrShaderState[index] != 1)
            Log("Arm ASR: shader %u is not valid", unsigned(index));
    }
    return s_asrShaderState[index] == 1 ? &s_asrShaders[index] : nullptr;
}

// What ASR asks for: textures in these formats (no buffer but the upload ones that carry a texture's first contents).
DkImageFormat AsrDkFormat(arm::FfxmSurfaceFormat format)
{
    switch (format)
    {
    case arm::FFXM_SURFACE_FORMAT_R32G32B32A32_FLOAT: return DkImageFormat_RGBA32_Float;
    case arm::FFXM_SURFACE_FORMAT_R16G16B16A16_FLOAT: return DkImageFormat_RGBA16_Float;
    case arm::FFXM_SURFACE_FORMAT_R32G32_FLOAT: return DkImageFormat_RG32_Float;
    case arm::FFXM_SURFACE_FORMAT_R32_UINT: return DkImageFormat_R32_Uint;
    case arm::FFXM_SURFACE_FORMAT_R8G8B8A8_UNORM: return DkImageFormat_RGBA8_Unorm;
    case arm::FFXM_SURFACE_FORMAT_R11G11B10_FLOAT: return DkImageFormat_RG11B10_Float;
    case arm::FFXM_SURFACE_FORMAT_R16G16_FLOAT: return DkImageFormat_RG16_Float;
    case arm::FFXM_SURFACE_FORMAT_R16_FLOAT: return DkImageFormat_R16_Float;
    case arm::FFXM_SURFACE_FORMAT_R16_UNORM: return DkImageFormat_R16_Unorm;
    case arm::FFXM_SURFACE_FORMAT_R16_SNORM: return DkImageFormat_R16_Snorm;
    case arm::FFXM_SURFACE_FORMAT_R8_UNORM: return DkImageFormat_R8_Unorm;
    case arm::FFXM_SURFACE_FORMAT_R8_SNORM: return DkImageFormat_R8_Snorm;
    case arm::FFXM_SURFACE_FORMAT_R8G8_UNORM: return DkImageFormat_RG8_Unorm;
    case arm::FFXM_SURFACE_FORMAT_R32_FLOAT: return DkImageFormat_R32_Float;
    default: return DkImageFormat(0);
    }
}

// The formats a clear may target: ASR clears through a render target binding, and a texture is made renderable only in
// one of the colour formats every Maxwell render target takes (a format deko3d refuses would abort in the release lib).
bool AsrRenderable(DkImageFormat format)
{
    switch (format)
    {
    case DkImageFormat_RGBA32_Float:
    case DkImageFormat_RGBA16_Float:
    case DkImageFormat_RG32_Float:
    case DkImageFormat_R32_Float:
    case DkImageFormat_RG16_Float:
    case DkImageFormat_R16_Float:
    case DkImageFormat_RG11B10_Float:
    case DkImageFormat_RGBA8_Unorm:
    case DkImageFormat_RG8_Unorm:
    case DkImageFormat_R8_Unorm:
    case DkImageFormat_R32_Uint:
        return true;
    default:
        return false;
    }
}

// Every resource ASR knows, by FfxmResourceInternal index. Index 0 is the null resource (an absent reactive mask);
// the textures ASR creates follow, then the frame's registered inputs, dropped at the end of each dispatch.
struct AsrResource
{
    arm::FfxmResourceDescription desc = {};
    bool live = false;
    Texture *external = nullptr; // a registered engine texture
    Range mem;                   // owned: the image, or an upload buffer
    DkImage image = {};
    DkImageLayout layout = {};
    DkImageFormat format = DkImageFormat(0);
    bool renderable = false;
    DkGpuAddr buffer = 0; // upload buffers
    uint32_t srvId = 0;   // image descriptor sampled through
    uint32_t uavId[16] = {}; // image descriptor of each level, for load/store
    char name[40] = {};      // ASR's name for it (the traced frame's probes)
};
std::vector<AsrResource> s_asrRes;


// Image descriptors for ASR's textures: a range of the pool taken once. Ids are handed out in order and never reused:
// a context is made again only when the sizes or the preset change, and a frame still on the GPU may read the old ones.
constexpr uint32_t kAsrDescIds = 1024;
uint32_t s_asrDescBase = 0, s_asrDescNext = 0;

uint32_t AsrDescriptor(const DkImage *image, uint32_t mip, bool loadStore, bool allLevels)
{
    if (!s_asrDescBase)
    {
        if (s_imgNext + kAsrDescIds > kImgPoolCap)
            return 0;
        s_asrDescBase = s_imgNext;
        s_imgNext += kAsrDescIds;
    }
    if (s_asrDescNext >= kAsrDescIds)
        return 0;
    const uint32_t id = s_asrDescBase + s_asrDescNext++;
    DkImageView view;
    dkImageViewDefaults(&view, image);
    if (!allLevels)
    {
        view.mipLevelOffset = uint8_t(mip);
        view.mipLevelCount = 1;
    }
    dkImageDescriptorInitialize(reinterpret_cast<DkImageDescriptor *>(s_imgPoolCpu) + id, &view, loadStore, false);
    return id;
}

// The pipeline behind an FfxmPipelineState: the shader of each stage and where each of the job's resources goes.
struct AsrTextureSlot
{
    uint8_t slot, resource, sampler; // deko3d texture slot, index in the job's srvTextures, sampler kind
};
struct AsrPipeline
{
    uint16_t shader = 0;
    bool compute = false;
    std::vector<AsrTextureSlot> textures;
};

struct AsrJob
{
    arm::FfxmGpuJobDescription job;
};
std::vector<AsrJob> s_asrJobs;

AsrResource *AsrGet(arm::FfxmResourceInternal r)
{
    return r.internalIndex > 0 && size_t(r.internalIndex) < s_asrRes.size() && s_asrRes[r.internalIndex].live
               ? &s_asrRes[r.internalIndex]
               : nullptr;
}

void AsrName(wchar_t *out, const char *name)
{
    size_t i = 0;
    for (; name[i] && i + 1 < 64; ++i)
        out[i] = wchar_t(name[i]);
    out[i] = 0;
}

uint32_t AsrGetSdkVersion(arm::FfxmInterface *)
{
    return FFXM_SDK_MAKE_VERSION(FFXM_SDK_VERSION_MAJOR, FFXM_SDK_VERSION_MINOR, FFXM_SDK_VERSION_PATCH);
}

arm::FfxmErrorCode AsrCreateBackendContext(arm::FfxmInterface *, arm::FfxmUInt32 *effectContextId)
{
    s_asrRes.clear();
    s_asrRes.emplace_back(); // the null resource
    s_asrJobs.clear();
    *effectContextId = 0;
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrGetDeviceCapabilities(arm::FfxmInterface *, arm::FfxmDeviceCapabilities *caps)
{
    caps->minimumSupportedShaderModel = arm::FFXM_SHADER_MODEL_5_1;
    caps->waveLaneCountMin = 32;
    caps->waveLaneCountMax = 32;
    caps->fp16Supported = false; // the DKSH are the 32-bit variants
    caps->raytracingSupported = false;
    return arm::FFXM_OK;
}

void AsrFree(AsrResource &r)
{
    if (r.mem.mem)
        FreeLater(r.mem); // a frame the GPU runs may still read it
    r = AsrResource();
}

arm::FfxmErrorCode AsrDestroyBackendContext(arm::FfxmInterface *, arm::FfxmUInt32)
{
    for (AsrResource &r : s_asrRes)
        if (r.live && !r.external)
            AsrFree(r);
    s_asrRes.clear();
    s_asrJobs.clear();
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrCreateResource(arm::FfxmInterface *iface, const arm::FfxmCreateResourceDescription *create,
                                     arm::FfxmUInt32, arm::FfxmResourceInternal *out)
{
    AsrResource r;
    r.desc = create->resourceDescription;
    r.live = true;
    for (size_t i = 0; create->name && create->name[i] && i + 1 < sizeof(r.name); ++i)
        r.name[i] = create->name[i] < 128 ? char(create->name[i]) : '?';
    if (create->resourceDescription.type == arm::FFXM_RESOURCE_TYPE_BUFFER)
    {
        // Only upload buffers: the first contents of a texture, copied by a job.
        if (create->heapType != arm::FFXM_HEAP_TYPE_UPLOAD)
            return arm::FFXM_ERROR_BACKEND_API_ERROR;
        r.mem = Allocate(s_dataPool, create->resourceDescription.width, DK_MEMBLOCK_ALIGNMENT);
        if (!r.mem.mem)
            return arm::FFXM_ERROR_OUT_OF_MEMORY;
        r.buffer = dkMemBlockGetGpuAddr(r.mem.mem) + r.mem.offset;
        if (create->initData)
            std::memcpy(static_cast<uint8_t *>(dkMemBlockGetCpuAddr(r.mem.mem)) + r.mem.offset, create->initData,
                        std::min<size_t>(create->initDataSize, create->resourceDescription.width));
        out->internalIndex = int32_t(s_asrRes.size());
        s_asrRes.push_back(r);
        return arm::FFXM_OK;
    }
    if (create->resourceDescription.type != arm::FFXM_RESOURCE_TYPE_TEXTURE2D)
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    r.format = AsrDkFormat(create->resourceDescription.format);
    // The balanced and performance shaders render a signed reactive history in R8_SNORM, a format left out of the
    // renderable ones; shaders only see floats in -1..1 there, which R16F keeps (it is never a storage image or
    // uploaded).
    if (r.format == DkImageFormat_R8_Snorm && (r.desc.usage & arm::FFXM_RESOURCE_USAGE_RENDERTARGET) &&
        !create->initData && !(r.desc.usage & arm::FFXM_RESOURCE_USAGE_UAV))
        r.format = DkImageFormat_R16_Float;
    if (!r.format)
    {
        Log("Arm ASR: texture format %d has no deko3d equivalent", int(create->resourceDescription.format));
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    }
    uint32_t mips = r.desc.mipCount;
    if (!mips)
        for (uint32_t size = std::max(r.desc.width, r.desc.height); size; size >>= 1)
            ++mips;
    mips = std::min<uint32_t>(mips, 16);
    r.desc.mipCount = mips;
    const bool uav = (r.desc.usage & arm::FFXM_RESOURCE_USAGE_UAV) != 0;
    r.renderable = AsrRenderable(r.format);
    if ((r.desc.usage & arm::FFXM_RESOURCE_USAGE_RENDERTARGET) && !r.renderable)
    {
        Log("Arm ASR: render target format %d is not renderable here", int(create->resourceDescription.format));
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    }
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, s_device);
    lm.type = DkImageType_2D;
    lm.flags = (r.renderable ? DkImageFlags_UsageRender : 0u) | (uav ? DkImageFlags_UsageLoadStore : 0u);
    lm.format = r.format;
    lm.dimensions[0] = r.desc.width;
    lm.dimensions[1] = r.desc.height;
    lm.dimensions[2] = 1;
    lm.mipLevels = mips;
    dkImageLayoutInitialize(&r.layout, &lm);
    r.mem = Allocate(s_imagePool, uint32_t(dkImageLayoutGetSize(&r.layout)), dkImageLayoutGetAlignment(&r.layout));
    if (!r.mem.mem)
        return arm::FFXM_ERROR_OUT_OF_MEMORY;
    dkImageInitialize(&r.image, &r.layout, r.mem.mem, r.mem.offset);
    const int32_t index = int32_t(s_asrRes.size());
    s_asrRes.push_back(r);
    AsrResource &stored = s_asrRes.back(); // the descriptors point at the stored DkImage
    stored.srvId = AsrDescriptor(&stored.image, 0, false, true);
    bool described = stored.srvId != 0;
    if (uav)
        for (uint32_t m = 0; m < mips; ++m)
            described = described && (stored.uavId[m] = AsrDescriptor(&stored.image, m, true, false)) != 0;
    if (!described)
    {
        Log("Arm ASR: no image descriptor left");
        AsrFree(stored);
        return arm::FFXM_ERROR_OUT_OF_MEMORY;
    }
    out->internalIndex = index;
    if (create->initData)
    {
        // Through an upload buffer and a copy job, as Arm's Vulkan backend does: the copy is recorded with the jobs.
        arm::FfxmCreateResourceDescription upload = {};
        upload.heapType = arm::FFXM_HEAP_TYPE_UPLOAD;
        upload.resourceDescription.type = arm::FFXM_RESOURCE_TYPE_BUFFER;
        upload.resourceDescription.width = create->initDataSize;
        upload.initData = create->initData;
        upload.initDataSize = create->initDataSize;
        arm::FfxmResourceInternal source;
        const arm::FfxmErrorCode e = AsrCreateResource(iface, &upload, 0, &source);
        if (e != arm::FFXM_OK)
            return e;
        arm::FfxmGpuJobDescription copy = {arm::FFXM_GPU_JOB_COPY};
        copy.copyJobDescriptor.src = source;
        copy.copyJobDescriptor.dst = *out;
        s_asrJobs.push_back({copy});
    }
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrDestroyResource(arm::FfxmInterface *, arm::FfxmResourceInternal resource)
{
    if (AsrResource *r = AsrGet(resource); r && !r->external)
        AsrFree(*r);
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrRegisterResource(arm::FfxmInterface *, const arm::FfxmResource *in, arm::FfxmUInt32,
                                       arm::FfxmResourceInternal *out)
{
    if (!in->resource)
    {
        out->internalIndex = 0;
        return arm::FFXM_OK;
    }
    AsrResource r;
    r.live = true;
    r.external = static_cast<Texture *>(in->resource);
    r.desc = in->description;
    r.format = r.external->dkFormat;
    r.renderable = true; // the engine's render targets
    r.srvId = uint32_t(r.external->descId);
    for (size_t i = 0; in->name[i] && i + 1 < sizeof(r.name); ++i)
        r.name[i] = in->name[i] < 128 ? char(in->name[i]) : '?';
    out->internalIndex = int32_t(s_asrRes.size());
    s_asrRes.push_back(r);
    return arm::FFXM_OK;
}

arm::FfxmResource AsrGetResource(arm::FfxmInterface *, arm::FfxmResourceInternal resource)
{
    arm::FfxmResource out = {};
    if (const AsrResource *r = AsrGet(resource))
    {
        out.resource = r->external ? static_cast<void *>(r->external) : const_cast<DkImage *>(&r->image);
        out.description = r->desc;
    }
    return out;
}

arm::FfxmErrorCode AsrUnregisterResources(arm::FfxmInterface *, arm::FfxmCommandList, arm::FfxmUInt32)
{
    while (s_asrRes.size() > 1 && s_asrRes.back().external)
        s_asrRes.pop_back();
    return arm::FFXM_OK;
}

arm::FfxmResourceDescription AsrGetResourceDescription(arm::FfxmInterface *, arm::FfxmResourceInternal resource)
{
    const AsrResource *r = AsrGet(resource);
    return r ? r->desc : arm::FfxmResourceDescription{};
}

arm::FfxmErrorCode AsrCreatePipeline(arm::FfxmInterface *, arm::FfxmEffect, arm::FfxmPass pass,
                                     arm::FfxmShaderQuality, uint32_t permutationOptions,
                                     const arm::FfxmPipelineDescription *, arm::FfxmUInt32,
                                     arm::FfxmPipelineState *out)
{
    if ((permutationOptions & asr::kFixedFlags) != asr::kFixedFlags)
    {
        Log("Arm ASR: permutation 0x%x lacks the flags the shaders were made with (0x%x)", permutationOptions,
            asr::kFixedFlags);
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    }
    const uint32_t varied = permutationOptions & asr::kVariedFlags;
    const asr::Permutation *found = nullptr;
    for (const asr::Permutation &p : asr::kPermutations)
        if (p.pass == uint32_t(pass) && p.flags == varied)
            found = &p;
    if (!found || !AsrShader(found->shader))
    {
        Log("Arm ASR: no shader for pass %d, flags 0x%x", int(pass), permutationOptions);
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    }
    const asr::Shader &shader = asr::kShaders[found->shader];
    AsrPipeline *pipeline = new AsrPipeline();
    pipeline->shader = found->shader;
    pipeline->compute = shader.stage == 2;
    *out = arm::FfxmPipelineState();
    out->pipeline = pipeline;
    // The job's arrays follow these bindings, in this order: one texture per name, even when the shader reads it
    // through several samplers (several deko3d slots).
    for (uint8_t i = 0; i < shader.srvCount; ++i)
    {
        const asr::Binding &b = shader.srv[i];
        wchar_t name[64];
        AsrName(name, b.name);
        uint32_t resource = 0;
        while (resource < out->srvTextureCount && wcscmp(name, out->srvTextureBindings[resource].name))
            ++resource;
        if (resource == out->srvTextureCount)
        {
            arm::FfxmResourceBinding &binding = out->srvTextureBindings[out->srvTextureCount++];
            binding.slotIndex = b.vkBinding;
            binding.bindCount = 1;
            std::memcpy(binding.name, name, sizeof(name));
        }
        pipeline->textures.push_back({b.slot, uint8_t(resource), b.sampler});
    }
    for (uint8_t i = 0; i < shader.uavCount; ++i)
    {
        arm::FfxmResourceBinding &binding = out->uavTextureBindings[out->uavTextureCount++];
        binding.slotIndex = shader.uav[i].slot;
        binding.bindCount = 1;
        AsrName(binding.name, shader.uav[i].name);
    }
    for (uint8_t i = 0; i < shader.rtCount; ++i)
    {
        arm::FfxmResourceBinding &binding = out->rtBindings[out->rtCount++];
        binding.slotIndex = shader.rt[i].slot;
        binding.bindCount = 1;
        AsrName(binding.name, shader.rt[i].name);
    }
    for (uint8_t i = 0; i < shader.cbvCount; ++i)
    {
        arm::FfxmResourceBinding &binding = out->constantBufferBindings[out->constCount++];
        binding.slotIndex = shader.cbv[i].slot;
        binding.bindCount = 1;
        AsrName(binding.name, shader.cbv[i].name);
    }
    if (!pipeline->compute && !AsrShader(AsrVertexShader()))
        return arm::FFXM_ERROR_BACKEND_API_ERROR;
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrDestroyPipeline(arm::FfxmInterface *, arm::FfxmPipelineState *pipeline, arm::FfxmUInt32)
{
    if (pipeline)
    {
        delete static_cast<AsrPipeline *>(pipeline->pipeline);
        pipeline->pipeline = nullptr;
    }
    return arm::FFXM_OK;
}

arm::FfxmErrorCode AsrScheduleGpuJob(arm::FfxmInterface *, const arm::FfxmGpuJobDescription *job)
{
    s_asrJobs.push_back({*job}); // a fragment job points at its pipeline state, which the context keeps
    return arm::FFXM_OK;
}

// The uniform blocks, textures and images of one job's stage.
bool AsrBindResources(DkCmdBuf cmd, DkStage stage, const arm::FfxmPipelineState &state, const AsrPipeline &pipeline,
                      const arm::FfxmResourceInternal *srv, const arm::FfxmResourceInternal *uav,
                      const uint32_t *uavMips, const arm::FfxmConstantBuffer *cbs)
{
    for (uint32_t i = 0; i < state.constCount; ++i)
    {
        const uint32_t bytes = cbs[i].num32BitEntries * 4u;
        const UniformSlice slice = AllocUniforms(cbs[i].data, bytes);
        if (!slice.buffer)
            return false;
        dkCmdBufBindUniformBuffer(cmd, stage, state.constantBufferBindings[i].slotIndex, s_uboGpu + slice.offset,
                                  AlignUp(bytes, DK_UNIFORM_BUF_ALIGNMENT));
    }
    static const SamplerDesc kPoint = {Filter::Nearest, Filter::Nearest, MipFilter::Nearest, Address::Clamp,
                                       Address::Clamp, Address::Clamp, 1, false};
    static const SamplerDesc kLinear = {Filter::Linear, Filter::Linear, MipFilter::Linear, Address::Clamp,
                                        Address::Clamp, Address::Clamp, 1, false};
    const int samplers[3] = {static_cast<const Sampler *>(deko3d::GetSampler(kPoint))->descId,
                             static_cast<const Sampler *>(deko3d::GetSampler(kPoint))->descId,
                             static_cast<const Sampler *>(deko3d::GetSampler(kLinear))->descId};
    DkResHandle textures[32] = {};
    uint32_t textureCount = 0;
    for (const AsrTextureSlot &t : pipeline.textures)
    {
        const AsrResource *r = AsrGet(srv[t.resource]);
        textures[t.slot] = dkMakeTextureHandle(r ? r->srvId : 0, samplers[t.sampler]);
        textureCount = std::max<uint32_t>(textureCount, t.slot + 1u);
    }
    if (textureCount)
        dkCmdBufBindTextures(cmd, stage, 0, textures, textureCount);
    DkResHandle images[8] = {};
    uint32_t imageCount = 0;
    for (uint32_t i = 0; i < state.uavTextureCount; ++i)
    {
        const AsrResource *r = AsrGet(uav[i]);
        const uint32_t mip = uavMips ? uavMips[i] : 0;
        if (!r || r->external || mip >= 16 || !r->uavId[mip])
        {
            Log("Arm ASR: image %u of the job has no load/store view", unsigned(i));
            return false;
        }
        const uint32_t slot = state.uavTextureBindings[i].slotIndex;
        images[slot] = dkMakeImageHandle(r->uavId[mip]);
        imageCount = std::max(imageCount, slot + 1);
    }
    if (imageCount)
        dkCmdBufBindImages(cmd, stage, 0, images, imageCount);
    return true;
}

void AsrBindTarget(DkCmdBuf cmd, const DkImage *image, uint32_t mip, uint32_t width, uint32_t height)
{
    DkImageView view;
    dkImageViewDefaults(&view, image);
    view.mipLevelOffset = uint8_t(mip);
    view.mipLevelCount = 1;
    const DkImageView *views[1] = {&view};
    dkCmdBufBindRenderTargets(cmd, views, 1, nullptr);
    const DkViewport viewport = {0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
    const DkScissor scissor = {0, 0, width, height};
    dkCmdBufSetViewports(cmd, 0, &viewport, 1);
    dkCmdBufSetScissors(cmd, 0, &scissor, 1); // deko3d always scissors
}

const DkImage *AsrImage(const AsrResource &r)
{
    return r.external ? &r.external->image : &r.image;
}

bool AsrRecord(DkCmdBuf cmd, const arm::FfxmGpuJobDescription &job)
{
    switch (job.jobType)
    {
    case arm::FFXM_GPU_JOB_COPY:
    {
        const AsrResource *src = AsrGet(job.copyJobDescriptor.src), *dst = AsrGet(job.copyJobDescriptor.dst);
        if (!src || !dst)
            return false;
        DkImageView to;
        dkImageViewDefaults(&to, AsrImage(*dst));
        const DkImageRect rect = {0, 0, 0, dst->desc.width, dst->desc.height, 1};
        if (src->buffer)
        {
            const DkCopyBuf from = {src->buffer, 0, 0}; // tightly packed rows
            dkCmdBufCopyBufferToImage(cmd, &from, &to, &rect, 0);
        }
        else
        {
            DkImageView from;
            dkImageViewDefaults(&from, AsrImage(*src));
            dkCmdBufCopyImage(cmd, &from, &rect, &to, &rect, 0);
        }
        return true;
    }
    case arm::FFXM_GPU_JOB_CLEAR_FLOAT:
    {
        const AsrResource *r = AsrGet(job.clearJobDescriptor.target);
        if (!r || !r->renderable)
        {
            static bool logged = false;
            if (!logged)
                Log("Arm ASR: a clear's target is not renderable: left as it is");
            logged = true;
            return true;
        }
        // ASR clears its exposure (RG16F) to (-1, 1e8) and reads >= 1e8 as "no history yet". IEEE rounding turns 1e8
        // into infinity in a 16-bit float, but this clear stored 65504 on Ryujinx: the shader then blends the luma from
        // 65504 for seconds after each reset. Hand the clear the infinity itself.
        float c[4];
        std::memcpy(c, job.clearJobDescriptor.color, sizeof(c));
        if (r->format == DkImageFormat_R16_Float || r->format == DkImageFormat_RG16_Float ||
            r->format == DkImageFormat_RGBA16_Float)
            for (float &v : c)
                if (std::fabs(v) > 65504.0f)
                    v = std::copysign(std::numeric_limits<float>::infinity(), v);
        const uint32_t mips = r->external ? 1 : std::max<uint32_t>(r->desc.mipCount, 1);
        for (uint32_t m = 0; m < mips; ++m)
        {
            AsrBindTarget(cmd, AsrImage(*r), m, std::max(r->desc.width >> m, 1u), std::max(r->desc.height >> m, 1u));
            dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, c[0], c[1], c[2], c[3]);
        }
        return true;
    }
    case arm::FFXM_GPU_JOB_COMPUTE:
    {
        const arm::FfxmComputeJobDescription &d = job.computeJobDescriptor;
        const AsrPipeline *pipeline = static_cast<const AsrPipeline *>(d.pipeline.pipeline);
        const DkShader *shader = pipeline ? AsrShader(pipeline->shader) : nullptr;
        if (!shader)
            return false;
        dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &shader, 1);
        if (!AsrBindResources(cmd, DkStage_Compute, d.pipeline, *pipeline, d.srvTextures, d.uavTextures,
                              d.uavTextureMips, d.cbs))
            return false;
        dkCmdBufDispatchCompute(cmd, d.dimensions[0], d.dimensions[1], d.dimensions[2]);
        return true;
    }
    case arm::FFXM_GPU_JOB_FRAGMENT:
    {
        const arm::FfxmFragmentJobDescription &d = job.fragmentJobDescription;
        const AsrPipeline *pipeline = d.pipeline ? static_cast<const AsrPipeline *>(d.pipeline->pipeline) : nullptr;
        const DkShader *pixel = pipeline ? AsrShader(pipeline->shader) : nullptr;
        const DkShader *vertex = AsrShader(AsrVertexShader());
        if (!pixel || !vertex)
            return false;
        DkImageView views[8];
        const DkImageView *bound[8] = {};
        uint32_t count = 0;
        for (uint32_t i = 0; i < d.pipeline->rtCount && i < 8; ++i)
        {
            const AsrResource *r = AsrGet(d.rtTextures[i]);
            if (!r)
                return false;
            const uint32_t slot = d.pipeline->rtBindings[i].slotIndex;
            if (slot >= 8)
                return false;
            dkImageViewDefaults(&views[slot], AsrImage(*r));
            bound[slot] = &views[slot];
            count = std::max(count, slot + 1);
        }
        for (uint32_t i = 0; i < count; ++i)
            if (!bound[i])
                return false; // the outputs are at consecutive locations from 0
        dkCmdBufBindRenderTargets(cmd, bound, count, nullptr);
        const DkViewport viewport = {0.0f, 0.0f, float(d.viewport[0]), float(d.viewport[1]), 0.0f, 1.0f};
        const DkScissor scissor = {0, 0, d.viewport[0], d.viewport[1]};
        dkCmdBufSetViewports(cmd, 0, &viewport, 1);
        dkCmdBufSetScissors(cmd, 0, &scissor, 1);
        const DkShader *shaders[2] = {vertex, pixel};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
        DkRasterizerState raster;
        dkRasterizerStateDefaults(&raster);
        raster.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &raster);
        DkColorState color;
        dkColorStateDefaults(&color);
        dkCmdBufBindColorState(cmd, &color);
        DkColorWriteState write;
        dkColorWriteStateDefaults(&write);
        dkCmdBufBindColorWriteState(cmd, &write);
        DkDepthStencilState depth;
        dkDepthStencilStateDefaults(&depth);
        depth.depthTestEnable = false;
        depth.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(cmd, &depth);
        dkCmdBufBindVtxAttribState(cmd, nullptr, 0);
        dkCmdBufBindVtxBufferState(cmd, nullptr, 0);
        if (!AsrBindResources(cmd, DkStage_Fragment, *d.pipeline, *pipeline, d.srvTextures, d.uavTextures,
                              d.uavTextureMips, d.cbs))
            return false;
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
        return true;
    }
    }
    return false;
}

arm::FfxmErrorCode AsrExecuteGpuJobs(arm::FfxmInterface *, arm::FfxmCommandList commandList)
{
    DkCmdBuf cmd = static_cast<DkCmdBuf>(commandList);
    // Descriptors written from the CPU since the frame began (new textures) and the engine's targets just rendered.
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    bool ok = true;
    const unsigned timerSlot = s_swapchain ? s_swapchain->slot : 0;
    const DkGpuAddr timerBase = s_asrTimerMem ? dkMemBlockGetGpuAddr(s_asrTimerMem) + timerSlot * kAsrTimerCap * 32 : 0;
    uint32_t &timed = s_asrTimerJobs[timerSlot];
    for (const AsrJob &j : s_asrJobs)
    {
        const bool timeIt = timerBase && timed < kAsrTimerCap;
        if (timeIt)
            dkCmdBufReportCounter(cmd, DkCounter_Timestamp, timerBase + timed * 32);
        if (s_frameTrace)
        {
            const arm::FfxmGpuJobDescription &g = j.job;
            const AsrPipeline *pl = g.jobType == arm::FFXM_GPU_JOB_COMPUTE
                                        ? static_cast<const AsrPipeline *>(g.computeJobDescriptor.pipeline.pipeline)
                                    : g.jobType == arm::FFXM_GPU_JOB_FRAGMENT && g.fragmentJobDescription.pipeline
                                        ? static_cast<const AsrPipeline *>(g.fragmentJobDescription.pipeline->pipeline)
                                        : nullptr;
            Log("trace asr job type %d shader %d%s", int(g.jobType), pl ? int(pl->shader) : -1,
                g.jobType == arm::FFXM_GPU_JOB_COMPUTE
                    ? (" dispatch " + std::to_string(g.computeJobDescriptor.dimensions[0]) + "x" +
                       std::to_string(g.computeJobDescriptor.dimensions[1]))
                          .c_str()
                    : "");
            if (g.jobType == arm::FFXM_GPU_JOB_COMPUTE && pl)
                for (uint32_t c = 0; c < asr::kShaders[pl->shader].cbvCount; ++c)
                {
                    const arm::FfxmConstantBuffer &cb = g.computeJobDescriptor.cbs[c];
                    std::string words;
                    for (uint32_t w = 0; w < std::min<uint32_t>(cb.num32BitEntries, 8); ++w)
                        words += " " + std::to_string(cb.data[w]);
                    Log("trace asr job cb %u (%u words):%s", c, cb.num32BitEntries, words.c_str());
                }
        }
        if (!AsrRecord(cmd, j.job))
        {
            ok = false;
            Log("Arm ASR: job of type %d not recorded", int(j.job.jobType));
            break;
        }
        dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
        if (timeIt)
        {
            uint8_t kind = kAsrKindClear;
            const arm::FfxmGpuJobDescription &g = j.job;
            const AsrPipeline *pl = g.jobType == arm::FFXM_GPU_JOB_COMPUTE
                                        ? static_cast<const AsrPipeline *>(g.computeJobDescriptor.pipeline.pipeline)
                                    : g.jobType == arm::FFXM_GPU_JOB_FRAGMENT && g.fragmentJobDescription.pipeline
                                        ? static_cast<const AsrPipeline *>(g.fragmentJobDescription.pipeline->pipeline)
                                        : nullptr;
            if (g.jobType == arm::FFXM_GPU_JOB_COPY)
                kind = kAsrKindCopy;
            else if (pl)
                for (const asr::Permutation &perm : asr::kPermutations)
                    if (perm.shader == pl->shader && perm.pass < 8)
                    {
                        kind = perm.pass;
                        break;
                    }
            dkCmdBufReportCounter(cmd, DkCounter_Timestamp, timerBase + timed * 32 + 16);
            s_asrTimerKind[timerSlot][timed++] = kind;
        }
    }
    if (s_frameTrace && ok)
    {
        if (!s_asrProbeMem)
            s_asrProbeMem = MakeBlock(kAsrProbeStride * kAsrProbeCap, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        s_asrProbes.clear();
        for (size_t i = 1; s_asrProbeMem && i < s_asrRes.size() && s_asrProbes.size() < kAsrProbeCap; ++i)
        {
            const AsrResource &r = s_asrRes[i];
            if (!r.live || r.buffer || !r.desc.width)
                continue;
            const uint32_t mips = r.external ? 1 : std::max<uint32_t>(r.desc.mipCount, 1);
            for (uint32_t m = 0; m < mips && s_asrProbes.size() < kAsrProbeCap; ++m)
            {
                AsrProbe probe = {};
                std::memcpy(probe.name, r.name, sizeof(probe.name));
                if (m)
                    snprintf(probe.name, sizeof(probe.name), "%.30s mip %u", r.name, m);
                probe.format = r.format;
                probe.offset = uint32_t(s_asrProbes.size()) * kAsrProbeStride;
                DkImageView view;
                dkImageViewDefaults(&view, AsrImage(r));
                view.mipLevelOffset = m;
                view.mipLevelCount = 1;
                const DkImageRect texel = {m ? 0 : r.desc.width / 2, m ? 0 : r.desc.height / 2, 0, 1, 1, 1};
                const DkCopyBuf to = {dkMemBlockGetGpuAddr(s_asrProbeMem) + probe.offset, 0, 0};
                dkCmdBufCopyImageToBuffer(cmd, &view, &texel, &to, 0);
                s_asrProbes.push_back(probe);
            }
        }
        dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
    }
    s_asrJobs.clear();
    InvalidateBound(); // the engine's next draw binds its own state again
    return ok ? arm::FFXM_OK : arm::FFXM_ERROR_BACKEND_API_ERROR;
}

// One context per render size, output size, preset and depth kind, as the Vulkan backend keeps.
arm::FfxmInterface s_asrInterface = {};
arm::FfxmFsr2Context s_asrContext = {};
bool s_asrContextReady = false, s_asrFailed = false;
uint32_t s_asrKey[6] = {};
uint64_t s_asrScratch[64]; // the component only checks that a backend has scratch memory

bool AsrFail(const char *what, arm::FfxmErrorCode code)
{
    s_asrFailed = true;
    Log("Arm ASR: %s failed (0x%x): no temporal upscaling", what, unsigned(code));
    return false;
}

void AsrMessage(arm::FfxmMsgType type, const wchar_t *message)
{
    char text[256];
    size_t n = 0;
    for (; message && message[n] && n + 1 < sizeof(text); ++n)
        text[n] = message[n] < 128 ? char(message[n]) : '?';
    text[n] = 0;
    Log("Arm ASR %s: %s", type == arm::FFXM_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

arm::FfxmSurfaceFormat AsrFormat(Format format)
{
    switch (format)
    {
    case Format::RGBA8: return arm::FFXM_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA16F: return arm::FFXM_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case Format::RG16F: return arm::FFXM_SURFACE_FORMAT_R16G16_FLOAT;
    case Format::R32F: return arm::FFXM_SURFACE_FORMAT_R32_FLOAT;
    case Format::R8: return arm::FFXM_SURFACE_FORMAT_R8_UNORM;
    default: return arm::FFXM_SURFACE_FORMAT_UNKNOWN;
    }
}

arm::FfxmResource AsrInput(gb::Texture *handle, bool output)
{
    arm::FfxmResource r = {};
    Texture *t = static_cast<Texture *>(handle);
    if (!t)
        return r;
    r.resource = t;
    r.description.type = arm::FFXM_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = AsrFormat(t->desc.format);
    r.description.width = t->desc.width;
    r.description.height = t->desc.height;
    r.description.depth = 1;
    r.description.mipCount = 1;
    r.description.flags = arm::FFXM_RESOURCE_FLAGS_NONE;
    r.description.usage = output ? arm::FFXM_RESOURCE_USAGE_RENDERTARGET : arm::FFXM_RESOURCE_USAGE_READ_ONLY;
    r.state = output ? arm::FFXM_RESOURCE_STATE_UNORDERED_ACCESS : arm::FFXM_RESOURCE_STATE_GENERIC_READ;
    return r;
}

bool AsrContext(const TemporalUpscaleDesc &desc)
{
    if (!s_asrInterface.fpCreateBackendContext)
    {
        arm::FfxmInterface &i = s_asrInterface;
        i.fpGetSDKVersion = AsrGetSdkVersion;
        i.fpCreateBackendContext = AsrCreateBackendContext;
        i.fpGetDeviceCapabilities = AsrGetDeviceCapabilities;
        i.fpDestroyBackendContext = AsrDestroyBackendContext;
        i.fpCreateResource = AsrCreateResource;
        i.fpRegisterResource = AsrRegisterResource;
        i.fpGetResource = AsrGetResource;
        i.fpUnregisterResources = AsrUnregisterResources;
        i.fpGetResourceDescription = AsrGetResourceDescription;
        i.fpDestroyResource = AsrDestroyResource;
        i.fpCreateComputePipeline = AsrCreatePipeline;
        i.fpCreateGraphicsPipeline = AsrCreatePipeline;
        i.fpDestroyPipeline = AsrDestroyPipeline;
        i.fpScheduleGpuJob = AsrScheduleGpuJob;
        i.fpExecuteGpuJobs = AsrExecuteGpuJobs;
        i.scratchBuffer = s_asrScratch;
        i.scratchBufferSize = sizeof(s_asrScratch);
        i.device = s_device;
    }
    const bool infinite = !(desc.cameraFar < 1e30f);
    const uint32_t key[6] = {desc.renderWidth, desc.renderHeight, desc.outputWidth, desc.outputHeight,
                             uint32_t(desc.preset), infinite ? 1u : 0u};
    if (s_asrContextReady && !std::memcmp(key, s_asrKey, sizeof(key)))
        return true;
    if (s_asrContextReady)
    {
        arm::ffxmFsr2ContextDestroy(&s_asrContext); // its memory goes once the GPU is past this frame (FreeLater)
        s_asrContextReady = false;
    }
    arm::FfxmFsr2ContextDescription cd = {};
    cd.qualityMode = desc.preset == UpscalePreset::Performance ? arm::FFXM_FSR2_SHADER_QUALITY_MODE_PERFORMANCE
                     : desc.preset == UpscalePreset::Balanced  ? arm::FFXM_FSR2_SHADER_QUALITY_MODE_BALANCED
                                                               : arm::FFXM_FSR2_SHADER_QUALITY_MODE_QUALITY;
    // The flags asr_table.h's shaders were made with (kFixedFlags): low-resolution motion vectors, jitter cancellation.
    // No auto exposure: the engine's scene is already in display colours, so ASR's default exposure, 1, is right. The
    // pyramid still runs, for the lock pass's luma: its last workgroup is found with an image atomic, a SUATOM that
    // Ryujinx 1.1.1375 does not translate ("Invalid instruction"), so there it never writes and the exposure stays at
    // its clear value (-1), which turned every prepared colour black.
    cd.flags = arm::FFXM_FSR2_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION |
               (infinite ? arm::FFXM_FSR2_ENABLE_DEPTH_INFINITE : 0);
    cd.maxRenderSize = {desc.renderWidth, desc.renderHeight};
    cd.displaySize = {desc.outputWidth, desc.outputHeight};
    cd.backendInterface = s_asrInterface;
    cd.fpMessage = AsrMessage;
    const arm::FfxmErrorCode e = arm::ffxmFsr2ContextCreate(&s_asrContext, &cd);
    if (e != arm::FFXM_OK)
        return AsrFail("ffxmFsr2ContextCreate", e);
    s_asrContextReady = true;
    std::memcpy(s_asrKey, key, sizeof(key));
    Log("Arm ASR from %ux%u to %ux%u, %s shaders", desc.renderWidth, desc.renderHeight, desc.outputWidth,
        desc.outputHeight, desc.preset == UpscalePreset::Performance ? "performance"
                           : desc.preset == UpscalePreset::Balanced  ? "balanced"
                                                                     : "quality");
    return true;
}
} // namespace

bool TemporalUpscale(const TemporalUpscaleDesc &desc)
{
    Swapchain *s = s_swapchain;
    if (!s || s_asrFailed || !desc.color || !desc.depth || !desc.motion || !desc.output)
        return false;
    for (gb::Texture *input : {desc.color, desc.depth, desc.motion, desc.reactive, desc.output})
        if (input && AsrFormat(static_cast<Texture *>(input)->desc.format) == arm::FFXM_SURFACE_FORMAT_UNKNOWN)
        {
            Log("TemporalUpscale: a texture's format has no Arm ASR equivalent");
            return false;
        }
    BeginFrame(s);
    if (!AsrContext(desc))
        return false;
    arm::FfxmFsr2DispatchDescription d = {};
    d.commandList = s->cmd;
    d.color = AsrInput(desc.color, false);
    d.depth = AsrInput(desc.depth, false);
    d.motionVectors = AsrInput(desc.motion, false);
    d.reactive = AsrInput(desc.reactive, false);
    d.output = AsrInput(desc.output, true);
    d.jitterOffset = {desc.jitterX, desc.jitterY};
    d.motionVectorScale = {1.0f, 1.0f}; // already in render pixels
    d.renderSize = {desc.renderWidth, desc.renderHeight};
    // No sharpening on the Switch: its RCAS pass cost 2.0 of ASR's 23.3 ms a frame at 537 MHz (console, 480p to 720p).
    d.enableSharpening = false;
    d.frameTimeDelta = desc.frameMs;
    d.preExposure = 1.0f;
    d.reset = desc.reset;
    d.cameraNear = desc.cameraNear;
    d.cameraFar = desc.cameraFar;
    d.cameraFovAngleVertical = desc.verticalFov;
    d.viewSpaceToMetersFactor = 0.0254f; // the engine's units are inches
    const arm::FfxmErrorCode e = arm::ffxmFsr2ContextDispatch(&s_asrContext, &d);
    if (e != arm::FFXM_OK)
        return AsrFail("ffxmFsr2ContextDispatch", e);
    return true;
}

// Queries are not yet backed by GPU counters. They must still report a *ready* result: the engine's GetData spin
// loops (rb_sky, rb_corona, rb_superflare, rb_pixelcost) poll GetData and busy-wait while it returns S_FALSE, so a
// query that never completes hangs the render thread forever (the first-geometry hang, docs/PORTING.md). Occlusion
// reports a nonzero sample count so sun/flare/sky read as visible instead of fully occluded; timestamps report the
// CPU clock, which yields small positive frame-time deltas. TODO: real DkCounter_SamplesPassed / timestamps.
gb::Query *CreateQuery(QueryType type)
{
    Query *q = new Query;
    q->type = type;
    return q;
}
void DestroyQuery(gb::Query *q) { delete static_cast<Query *>(q); }
void BeginQuery(gb::Query *) {}
void EndQuery(gb::Query *) {}
bool QueryResult(gb::Query *handle, uint64_t *value)
{
    if (!value)
        return false;
    const Query *q = static_cast<const Query *>(handle);
    *value = (q && q->type == QueryType::Timestamp) ? armTicksToNs(armGetSystemTick()) : 0x10000ull;
    return true;
}
gb::Fence *InsertFence()
{
    return nullptr;
}
bool FenceReached(gb::Fence *)
{
    return true;
}
void DestroyFence(gb::Fence *) {}
void ResizeSwapchain(gb::Swapchain *, uint16_t, uint16_t) {}
void SetGamma(gb::Swapchain *, const uint16_t[256], const uint16_t[256], const uint16_t[256]) {}

const Backend &Table()
{
#define GB_DEKO3D_ENTRY(ret, name, params, args) &deko3d::name,
    static const Backend table = {&deko3d::Init, &deko3d::Name, GB_BACKEND_CALLS(GB_DEKO3D_ENTRY)};
#undef GB_DEKO3D_ENTRY
    return table;
}
} // namespace gb::deko3d
