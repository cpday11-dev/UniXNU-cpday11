/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Coolpad CPDAY11 (MT6789 / ARM Mali-G57 MC2 Valhall Gen 1 JM id 0x9093 r0p1)
 * Phase-3 Userspace Metal Plugin (NativeMaliMetal.bundle) for iPadOS 17.7.11 (21H461).
 *
 * Discovery Contract (verified against 21H461 Metal.framework _MTLRegisterDevices):
 *   1. IOServiceMatching("IOAcceleratorES") -> finds NativeMtkMaliAccelerator
 *   2. MetalPluginName = "NativeMaliMetal"  -> /System/Library/Extensions/NativeMaliMetal.bundle
 *   3. Info.plist NSPrincipalClass = "NativeMaliDevice" ([cls isSubclassOfClass:[_MTLDevice class]])
 *   4. [[NativeMaliDevice alloc] initWithAcceleratorPort:service] -> _MTLAddDevice(device)
 *
 * Kernel ABI: wraps MtkMaliAbi.h via MaliKernelBridge.h (open type 0x4D47 'MG',
 * Selectors 0..4: GetInfo, AllocBO/FreeBO, ImportIOSurface, SubmitJob, WaitFence/SyncBO).
 *
 * Compiled on Linux with clang-24 (-target arm64-apple-ios17.0 -fobjc-runtime=ios-17.0
 * -fno-objc-arc -Wall -Wextra -Werror) and linked as MH_BUNDLE with ld64.lld.
 */

#include "AirMetallib.h"
#include "MaliKernelBridge.h"
#include "MetalAbiDecl.h"
#include "ValhallDesc.h"
#include "ValhallShaders.h"

extern void *_Block_copy(const void *aBlock);
extern void _Block_release(const void *aBlock);

/* Phase-4/5 shader compiler hook: defaults to built-in Valhall v9 shader engine
 * (ValhallShaderBridge.c); Phase 5 can override with Mesa pan_shader_compile(arch=9). */
static ValhallShaderCompilerOps gValhallCompiler = { 0 };
static BOOL gValhallCompilerOverride = NO;

static void ensureDefaultValhallCompiler(void) {
    if (!gValhallCompilerOverride && !gValhallCompiler.compile_air_bitcode) {
        const ValhallShaderCompilerOps *ops = valhall_builtin_shader_compiler_ops();
        if (ops) {
            gValhallCompiler = *ops;
        }
    }
}

void native_mali_register_shader_compiler(const ValhallShaderCompilerOps *ops) {
    if (ops) {
        gValhallCompiler = *ops;
        gValhallCompilerOverride = YES;
    } else {
        memset(&gValhallCompiler, 0, sizeof(gValhallCompiler));
        gValhallCompilerOverride = NO;
    }
}

/* ============================================================================
 * 1. IOKit Live Transport for MaliKernelBridge.h
 * ============================================================================ */

typedef struct IoKitTransportCtx {
    io_service_t service;
    io_connect_t connect;
    uint64_t     registry_id;
} IoKitTransportCtx;

static int iokitCallStruct(void *raw,
                           uint32_t selector,
                           const void *inBuf,
                           size_t inSize,
                           void *outBuf,
                           size_t *outSize) {
    IoKitTransportCtx *ctx = (IoKitTransportCtx *)raw;
    if (!ctx || !ctx->connect) {
        return -1;
    }
    return (int)IOConnectCallStructMethod(ctx->connect, selector,
                                          inBuf, inSize, outBuf, outSize);
}

static int iokitMapMemory(void *raw,
                          uint32_t mapToken,
                          uint64_t *outAddr,
                          uint64_t *outSize) {
    IoKitTransportCtx *ctx = (IoKitTransportCtx *)raw;
    if (!ctx || !ctx->connect || !outAddr || !outSize) {
        return -1;
    }
    mach_vm_address_t addr = 0u;
    mach_vm_size_t sz = 0u;
    const kern_return_t kr = IOConnectMapMemory64(ctx->connect, mapToken,
                                                  mach_task_self(), &addr, &sz,
                                                  kIOMapAnywhere);
    if (kr != 0) {
        return (int)kr;
    }
    *outAddr = (uint64_t)addr;
    *outSize = (uint64_t)sz;
    return 0;
}

static int iokitUnmapMemory(void *raw, uint32_t mapToken, uint64_t addr) {
    IoKitTransportCtx *ctx = (IoKitTransportCtx *)raw;
    if (!ctx || !ctx->connect || !addr) {
        return -1;
    }
    return (int)IOConnectUnmapMemory64(ctx->connect, mapToken,
                                       mach_task_self(), (mach_vm_address_t)addr);
}

static void iokitCloseConn(void *raw) {
    IoKitTransportCtx *ctx = (IoKitTransportCtx *)raw;
    if (!ctx) {
        return;
    }
    if (ctx->connect) {
        (void)IOServiceClose(ctx->connect);
        ctx->connect = 0u;
    }
    if (ctx->service) {
        (void)IOObjectRelease(ctx->service);
        ctx->service = 0u;
    }
}

static bool bootArgEquals(const char *keyVal) {
    char args[1024];
    size_t len = sizeof(args) - 1u;
    memset(args, 0, sizeof(args));
    if (sysctlbyname("kern.bootargs", args, &len, NULL, 0u) != 0) {
        return false;
    }
    const size_t klen = strlen(keyVal);
    const char *p = args;
    while ((p = strstr(p, keyVal)) != NULL) {
        const bool startOk = (p == args || p[-1] == ' ');
        const bool endOk = (p[klen] == '\0' || p[klen] == ' ');
        if (startOk && endOk) {
            return true;
        }
        p += klen;
    }
    return false;
}

static void disableQuartzCoreCompression(void) {
    static const char *const kKeys[3] = {
        "CAEnableIOSurfaceCompression",
        "CAEnableFramebufferCompression",
        "CAEnableDeepFramebuffer",
    };
    for (size_t i = 0u; i < 3u; ++i) {
        CFStringRef key = CFStringCreateWithCString(NULL, kKeys[i], kCFStringEncodingUTF8);
        if (key) {
            CFPreferencesSetAppValue(key, kCFBooleanFalse, kCFPreferencesCurrentApplication);
            CFRelease(key);
        }
    }
}

/* ============================================================================
 * 2. Pixel Format Helpers (Metal -> Valhall v9 Render Target Encoding)
 * ============================================================================ */

static NSUInteger bytesPerPixelForFormat(MTLPixelFormat fmt) {
    switch (fmt) {
        case MTLPixelFormatR8Unorm:
        case MTLPixelFormatStencil8:
            return 1u;
        case MTLPixelFormatRG8Unorm:
            return 2u;
        case MTLPixelFormatRGBA8Unorm:
        case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatBGRA8Unorm:
        case MTLPixelFormatBGRA8Unorm_sRGB:
        case MTLPixelFormatRGB10A2Unorm:
        case MTLPixelFormatDepth32Float:
            return 4u;
        case MTLPixelFormatRGBA16Float:
        case MTLPixelFormatDepth32Float_Stencil8:
            return 8u;
        case MTLPixelFormatRGBA32Float:
            return 16u;
        default:
            return 4u;
    }
}

static bool mapMetalFormatToValhallRT(MTLPixelFormat fmt,
                                      uint32_t *outInternal,
                                      uint32_t *outWb,
                                      uint32_t *outSwizzle,
                                      bool *outSrgb) {
    switch (fmt) {
        case MTLPixelFormatRGBA8Unorm:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8G8B8A8;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outSrgb = false;
            return true;
        case MTLPixelFormatRGBA8Unorm_sRGB:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8G8B8A8;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outSrgb = true;
            return true;
        case MTLPixelFormatBGRA8Unorm:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8G8B8A8;
            *outSwizzle = VALHALL_SWIZZLE_BGRA;
            *outSrgb = false;
            return true;
        case MTLPixelFormatBGRA8Unorm_sRGB:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8G8B8A8;
            *outSwizzle = VALHALL_SWIZZLE_BGRA;
            *outSrgb = true;
            return true;
        case MTLPixelFormatR8Unorm:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8;
            *outSwizzle = VALHALL_SWIZZLE_R001;
            *outSrgb = false;
            return true;
        case MTLPixelFormatRG8Unorm:
            *outInternal = VALHALL_CB_FMT_R8G8B8A8;
            *outWb = VALHALL_WB_FMT_R8G8;
            *outSwizzle = VALHALL_SWIZZLE_RG01;
            *outSrgb = false;
            return true;
        case MTLPixelFormatRGB10A2Unorm:
            *outInternal = VALHALL_CB_FMT_R10G10B10A2;
            *outWb = VALHALL_WB_FMT_R10G10B10A2;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outSrgb = false;
            return true;
        case MTLPixelFormatRGBA16Float:
            *outInternal = VALHALL_CB_FMT_RGBA16F;
            *outWb = VALHALL_WB_FMT_RGBA16F;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outSrgb = false;
            return true;
        default:
            return false;
    }
}

static bool mapMetalFormatToValhallTexture(MTLPixelFormat fmt,
                                           uint32_t *outPixFmt,
                                           uint32_t *outSwizzle,
                                           uint32_t *outClumpFmt) {
    switch (fmt) {
        case MTLPixelFormatRGBA8Unorm:
            *outPixFmt = VALHALL_PIXFMT_RGBA8_UNORM;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW32;
            return true;
        case MTLPixelFormatRGBA8Unorm_sRGB:
            *outPixFmt = VALHALL_PIXFMT_RGBA8_SRGB;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW32;
            return true;
        case MTLPixelFormatBGRA8Unorm:
            *outPixFmt = VALHALL_PIXFMT_BGRA8_UNORM;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW32;
            return true;
        case MTLPixelFormatBGRA8Unorm_sRGB:
            *outPixFmt = VALHALL_PIXFMT_BGRA8_SRGB;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW32;
            return true;
        case MTLPixelFormatR8Unorm:
            *outPixFmt = VALHALL_PIXFMT_R8_UNORM;
            *outSwizzle = VALHALL_SWIZZLE_R001;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW8;
            return true;
        case MTLPixelFormatRG8Unorm:
            *outPixFmt = VALHALL_PIXFMT_RG8_UNORM;
            *outSwizzle = VALHALL_SWIZZLE_RG01;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW16;
            return true;
        case MTLPixelFormatRGBA16Float:
            *outPixFmt = VALHALL_PIXFMT_RGBA16F;
            *outSwizzle = VALHALL_SWIZZLE_RGBA;
            *outClumpFmt = VALHALL_CLUMP_FMT_RAW64;
            return true;
        default:
            return false;
    }
}

static uint32_t mapMetalFormatToValhallConv(MTLPixelFormat fmt) {
    switch (fmt) {
        case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatBGRA8Unorm_sRGB:
            return VALHALL_CONV_RGBA8_TB_SRGB;
        case MTLPixelFormatRGB10A2Unorm:
            return VALHALL_CONV_RGB10A2_TB;
        case MTLPixelFormatRGBA16Float:
            return VALHALL_CONV_RGBA16F;
        default:
            return VALHALL_CONV_RGBA8_TB;
    }
}

static id makeMaliError(NSInteger code, const char *msg) {
    NSString *domain = [NSString stringWithUTF8String:"org.cpday11.NativeMaliMetal"];
    NSString *key = [NSString stringWithUTF8String:"NSLocalizedDescription"];
    NSString *val = [NSString stringWithUTF8String:(msg ? msg : "Mali GPU error")];
    NSDictionary *info = [NSDictionary dictionaryWithObject:val forKey:key];
    return [NSError errorWithDomain:domain code:code userInfo:info];
}

/* ============================================================================
 * 3. Forward Class Declarations
 * ============================================================================ */

@class NativeMaliDevice;
@class NativeMaliCommandQueue;
@class NativeMaliCommandBuffer;
@class NativeMaliBuffer;
@class NativeMaliTexture;
@class NativeMaliBlitCommandEncoder;
@class NativeMaliComputeCommandEncoder;
@class NativeMaliRenderCommandEncoder;
@class NativeMaliLibrary;
@class NativeMaliFunction;
@class NativeMaliRenderPipelineState;
@class NativeMaliComputePipelineState;
@class NativeMaliDepthStencilState;
@class NativeMaliSamplerState;
@class NativeMaliFence;
@class NativeMaliEvent;

/* ============================================================================
 * 4. NativeMaliDevice : _MTLDevice (NSPrincipalClass)
 * ============================================================================ */

@interface NativeMaliDevice : _MTLDevice {
    IoKitTransportCtx        _ioCtx;
    MaliKernelClient         _kc;
    darwin_pthread_mutex_t   _lock;
    BOOL                     _lockInit;
    uint64_t                 _registryID;
    NSString                *_deviceName;
}
- (id)initWithAcceleratorPort:(uint32_t)port;
- (MaliKernelClient *)kernelClient;
- (void)lockKernel;
- (void)unlockKernel;
@end

/* ============================================================================
 * 5. NativeMaliBuffer (Selector 1 AllocBO + clientMemoryForType)
 * ============================================================================ */

@interface NativeMaliBuffer : NSObject {
    NativeMaliDevice   *_device;
    MaliMappedBo        _bo;
    NSUInteger          _requestedLength;
    MTLResourceOptions  _options;
    NSString           *_label;
}
- (id)initWithDevice:(NativeMaliDevice *)dev
              length:(NSUInteger)length
             options:(MTLResourceOptions)options
        initialBytes:(const void *)bytes;
- (const MaliMappedBo *)boInfo;
- (void *)contents;
- (NSUInteger)length;
- (uint64_t)gpuAddress;
- (id)device;
- (NSString *)label;
- (void)setLabel:(NSString *)label;
- (MTLStorageMode)storageMode;
- (MTLCPUCacheMode)cpuCacheMode;
- (MTLResourceOptions)resourceOptions;
- (void)didModifyRange:(NSRange)range;
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)desc
                        offset:(NSUInteger)offset
                   bytesPerRow:(NSUInteger)bytesPerRow;
@end

/* ============================================================================
 * 6. NativeMaliTexture (Selector 2 ImportIOSurface OR Selector 1 AllocBO)
 * ============================================================================ */

@interface NativeMaliTexture : NSObject {
    NativeMaliDevice   *_device;
    MaliMappedBo        _bo;
    NativeMaliBuffer   *_backingBuffer;
    IOSurfaceRef        _iosurface;
    NSUInteger          _iosurfacePlane;
    NSUInteger          _bufferOffset;
    NSUInteger          _bytesPerRow;
    NSUInteger          _width;
    NSUInteger          _height;
    NSUInteger          _depth;
    NSUInteger          _mipmapLevelCount;
    NSUInteger          _sampleCount;
    NSUInteger          _arrayLength;
    MTLPixelFormat      _pixelFormat;
    MTLTextureType      _textureType;
    MTLTextureUsage     _usage;
    MTLStorageMode      _storageMode;
    MTLCPUCacheMode     _cpuCacheMode;
    MTLResourceOptions  _resourceOptions;
    NSString           *_label;
    BOOL                _ownsBo;
}
- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(MTLTextureDescriptor *)desc;
- (id)initWithDevice:(NativeMaliDevice *)dev
          descriptor:(MTLTextureDescriptor *)desc
           iosurface:(IOSurfaceRef)surface
               plane:(NSUInteger)plane;
- (id)initWithBuffer:(NativeMaliBuffer *)buffer
          descriptor:(MTLTextureDescriptor *)desc
              offset:(NSUInteger)offset
         bytesPerRow:(NSUInteger)bytesPerRow;
- (uint64_t)boHandle;
- (uint64_t)gpuAddress;
- (void *)cpuBaseAddress;
- (NSUInteger)width;
- (NSUInteger)height;
- (NSUInteger)depth;
- (NSUInteger)bytesPerRow;
- (MTLPixelFormat)pixelFormat;
- (MTLTextureType)textureType;
- (NSUInteger)mipmapLevelCount;
- (NSUInteger)sampleCount;
- (NSUInteger)arrayLength;
- (MTLTextureUsage)usage;
- (IOSurfaceRef)iosurface;
- (NSUInteger)iosurfacePlane;
- (id)buffer;
- (NSUInteger)bufferOffset;
- (NSUInteger)bufferBytesPerRow;
- (id)device;
- (NSString *)label;
- (void)setLabel:(NSString *)label;
- (void)replaceRegion:(MTLRegion)region
          mipmapLevel:(NSUInteger)level
            withBytes:(const void *)pixelBytes
          bytesPerRow:(NSUInteger)bytesPerRow;
- (void)getBytes:(void *)pixelBytes
     bytesPerRow:(NSUInteger)bytesPerRow
      fromRegion:(MTLRegion)region
     mipmapLevel:(NSUInteger)level;
@end

/* ============================================================================
 * 7. Pipeline / Shader / State Objects
 * ============================================================================ */

@interface NativeMaliFunction : NSObject {
    NativeMaliDevice     *_device;
    NSString             *_name;
    NSString             *_label;
    NSUInteger            _functionType;
    ValhallCompiledShader _compiled;
    BOOL                  _hasCompiled;
    MaliMappedBo          _codeBo;
    MaliMappedBo          _secCodeBo;
    BOOL                  _hasSecCode;
}
- (id)initWithDevice:(NativeMaliDevice *)dev
                name:(NSString *)name
                type:(NSUInteger)type
            compiled:(const ValhallCompiledShader *)compiled;
- (uint64_t)shaderBinaryIova;
- (uint64_t)secondaryBinaryIova;
- (BOOL)hasCompiledBinary;
- (BOOL)hasSecondaryBinary;
- (const ValhallCompiledShader *)compiledInfo;
- (id)device;
- (NSString *)name;
- (NSUInteger)functionType;
@end

@interface NativeMaliLibrary : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
    uint8_t          *_blob;
    size_t            _blobLen;
    BOOL              _isSource;
    AirMetallibInfo   _mtlb;
    BOOL              _hasMtlb;
}
- (id)initWithDevice:(NativeMaliDevice *)dev
                data:(const void *)bytes
              length:(size_t)len
            isSource:(BOOL)isSource;
- (id)newFunctionWithName:(NSString *)functionName;
- (NSArray *)functionNames;
- (id)device;
@end

@interface NativeMaliRenderPipelineState : NSObject {
    NativeMaliDevice   *_device;
    NativeMaliFunction *_vertexFunc;
    NativeMaliFunction *_fragmentFunc;
    NSString           *_label;
    BOOL                _blendingEnabled;
    MTLPixelFormat      _colorPixelFormat;
}
- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(MTLRenderPipelineDescriptor *)desc;
- (NativeMaliFunction *)vertexFunction;
- (NativeMaliFunction *)fragmentFunction;
- (BOOL)isBlendingEnabled;
- (MTLPixelFormat)colorPixelFormat;
- (id)device;
- (NSString *)label;
@end

@interface NativeMaliComputePipelineState : NSObject {
    NativeMaliDevice   *_device;
    NativeMaliFunction *_computeFunc;
    NSString           *_label;
}
- (id)initWithDevice:(NativeMaliDevice *)dev function:(NativeMaliFunction *)fn label:(NSString *)label;
- (NativeMaliFunction *)computeFunction;
- (NSUInteger)maxTotalThreadsPerThreadgroup;
- (NSUInteger)threadExecutionWidth;
- (id)device;
- (NSString *)label;
@end

@interface NativeMaliDepthStencilState : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
}
- (id)initWithDevice:(NativeMaliDevice *)dev;
- (id)device;
@end

@interface NativeMaliSamplerState : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
    BOOL              _nearestFilter;
    BOOL              _clampToEdge;
}
- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(id)desc;
- (BOOL)nearestFilter;
- (BOOL)clampToEdge;
- (id)device;
@end

@interface NativeMaliFence : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
}
- (id)initWithDevice:(NativeMaliDevice *)dev;
- (id)device;
@end

@interface NativeMaliEvent : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
    uint64_t          _signaledValue;
}
- (id)initWithDevice:(NativeMaliDevice *)dev;
- (id)device;
- (uint64_t)signaledValue;
- (void)setSignaledValue:(uint64_t)v;
@end

/* ============================================================================
 * 8. Recorded Hardware Job Entry & Command Buffer / Queue / Encoders
 * ============================================================================ */

#define MALI_CMDBUF_MAX_JOBS     32u
#define MALI_CMDBUF_MAX_HANDLERS 16u
#define MALI_CMDBUF_MAX_SYNC_BOS 32u

typedef struct MaliRecordedJob {
    uint32_t     js_slot;
    uint32_t     flags;
    uint64_t     head_iova;
    uint64_t     target_bo_handle;
    MaliMappedBo cmd_bo;
    BOOL         owns_cmd_bo;
} MaliRecordedJob;

@interface NativeMaliCommandBuffer : NSObject {
    NativeMaliDevice       *_device;
    NativeMaliCommandQueue *_queue;
    NSString               *_label;
    MTLCommandBufferStatus  _status;
    NSError                *_error;
    uint64_t                _lastFence;
    uint64_t                _lastCycles;
    double                  _gpuStartTime;
    double                  _gpuEndTime;
    MaliRecordedJob         _jobs[MALI_CMDBUF_MAX_JOBS];
    uint32_t                _jobCount;
    uint64_t                _syncOutBos[MALI_CMDBUF_MAX_SYNC_BOS];
    uint32_t                _syncOutCount;
    MTLCommandBufferHandler _scheduledHandlers[MALI_CMDBUF_MAX_HANDLERS];
    uint32_t                _scheduledCount;
    MTLCommandBufferHandler _completedHandlers[MALI_CMDBUF_MAX_HANDLERS];
    uint32_t                _completedCount;
}
- (id)initWithQueue:(NativeMaliCommandQueue *)queue device:(NativeMaliDevice *)dev;
- (BOOL)appendRecordedJob:(const MaliRecordedJob *)job;
- (void)noteOutputBoHandle:(uint64_t)boHandle;
- (void)failWithCode:(NSInteger)code message:(const char *)msg;
- (NativeMaliDevice *)device;
- (NativeMaliCommandQueue *)commandQueue;
- (MTLCommandBufferStatus)status;
- (NSError *)error;
- (void)enqueue;
- (void)commit;
- (void)waitUntilScheduled;
- (void)waitUntilCompleted;
- (void)addScheduledHandler:(MTLCommandBufferHandler)block;
- (void)addCompletedHandler:(MTLCommandBufferHandler)block;
- (id)blitCommandEncoder;
- (id)computeCommandEncoder;
- (id)computeCommandEncoderWithDispatchType:(NSUInteger)dispatchType;
- (id)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)renderPassDescriptor;
- (double)GPUStartTime;
- (double)GPUEndTime;
@end

@interface NativeMaliCommandQueue : NSObject {
    NativeMaliDevice *_device;
    NSString         *_label;
}
- (id)initWithDevice:(NativeMaliDevice *)dev;
- (id)device;
- (id)commandBuffer;
- (id)commandBufferWithUnretainedReferences;
- (id)commandBufferWithDescriptor:(id)desc;
@end

@interface NativeMaliBlitCommandEncoder : NSObject {
    NativeMaliCommandBuffer *_cmdBuf;
    NSString                *_label;
    BOOL                     _ended;
}
- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb;
- (void)copyFromBuffer:(NativeMaliBuffer *)src
          sourceOffset:(NSUInteger)srcOffset
              toBuffer:(NativeMaliBuffer *)dst
     destinationOffset:(NSUInteger)dstOffset
                  size:(NSUInteger)size;
- (void)fillBuffer:(NativeMaliBuffer *)buffer range:(NSRange)range value:(uint8_t)value;
- (void)copyFromTexture:(NativeMaliTexture *)src
            sourceSlice:(NSUInteger)srcSlice
            sourceLevel:(NSUInteger)srcLevel
           sourceOrigin:(MTLOrigin)srcOrigin
             sourceSize:(MTLSize)srcSize
              toTexture:(NativeMaliTexture *)dst
       destinationSlice:(NSUInteger)dstSlice
       destinationLevel:(NSUInteger)dstLevel
      destinationOrigin:(MTLOrigin)dstOrigin;
- (void)copyFromBuffer:(NativeMaliBuffer *)src
          sourceOffset:(NSUInteger)srcOffset
     sourceBytesPerRow:(NSUInteger)srcBpr
   sourceBytesPerImage:(NSUInteger)srcBpi
            sourceSize:(MTLSize)srcSize
             toTexture:(NativeMaliTexture *)dst
      destinationSlice:(NSUInteger)dstSlice
      destinationLevel:(NSUInteger)dstLevel
     destinationOrigin:(MTLOrigin)dstOrigin;
- (void)copyFromTexture:(NativeMaliTexture *)src
            sourceSlice:(NSUInteger)srcSlice
            sourceLevel:(NSUInteger)srcLevel
           sourceOrigin:(MTLOrigin)srcOrigin
             sourceSize:(MTLSize)srcSize
               toBuffer:(NativeMaliBuffer *)dst
      destinationOffset:(NSUInteger)dstOffset
 destinationBytesPerRow:(NSUInteger)dstBpr
destinationBytesPerImage:(NSUInteger)dstBpi;
- (void)synchronizeResource:(id)resource;
- (void)endEncoding;
@end

@interface NativeMaliComputeCommandEncoder : NSObject {
    NativeMaliCommandBuffer        *_cmdBuf;
    NativeMaliComputePipelineState *_pipeline;
    NativeMaliBuffer               *_buffers[16];
    NSUInteger                      _bufferOffsets[16];
    NativeMaliTexture              *_textures[16];
    NSString                       *_label;
    BOOL                            _ended;
}
- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb;
- (void)setComputePipelineState:(NativeMaliComputePipelineState *)state;
- (void)setBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setTexture:(NativeMaliTexture *)texture atIndex:(NSUInteger)index;
- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid
       threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup;
- (void)dispatchThreads:(MTLSize)threadsPerGrid
  threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup;
- (void)endEncoding;
@end

@interface NativeMaliRenderCommandEncoder : NSObject {
    NativeMaliCommandBuffer       *_cmdBuf;
    NativeMaliRenderPipelineState *_pipeline;
    NativeMaliTexture             *_colorTarget;
    MTLLoadAction                  _colorLoadAction;
    MTLStoreAction                 _colorStoreAction;
    MTLClearColor                  _clearColor;
    MTLViewport                    _viewport;
    MTLScissorRect                 _scissor;
    NativeMaliBuffer              *_vbufs[16];
    NSUInteger                     _voffs[16];
    NativeMaliBuffer              *_fbufs[16];
    NSUInteger                     _foffs[16];
    NativeMaliTexture             *_ftexs[16];
    NativeMaliSamplerState        *_fsamps[16];
    MaliMappedBo                   _rpBo;
    BOOL                           _hasRpBo;
    uint32_t                       _drawArenaOff;
    uint32_t                       _firstDrawOff;
    uint32_t                       _lastDrawOff;
    uint16_t                       _drawCount;
    NSString                      *_label;
    BOOL                           _emittedClear;
    BOOL                           _ended;
}
- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb
                 descriptor:(MTLRenderPassDescriptor *)desc;
- (void)setRenderPipelineState:(NativeMaliRenderPipelineState *)state;
- (void)setDepthStencilState:(NativeMaliDepthStencilState *)state;
- (void)setViewport:(MTLViewport)viewport;
- (void)setScissorRect:(MTLScissorRect)rect;
- (void)setVertexBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setFragmentBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setFragmentTexture:(NativeMaliTexture *)texture atIndex:(NSUInteger)index;
- (void)setFragmentSamplerState:(NativeMaliSamplerState *)sampler atIndex:(NSUInteger)index;
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount;
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount
         instanceCount:(NSUInteger)instanceCount;
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(NativeMaliBuffer *)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset;
- (void)endEncoding;
@end

/* ============================================================================
 * 9. Implementations
 * ============================================================================ */

@implementation NativeMaliBuffer

- (id)initWithDevice:(NativeMaliDevice *)dev
              length:(NSUInteger)length
             options:(MTLResourceOptions)options
        initialBytes:(const void *)bytes {
    self = [super init];
    if (!self) {
        return nil;
    }
    if (!dev || length == 0u || length > (NSUInteger)MTK_MALI_MAX_BO_BYTES) {
        [self release];
        return nil;
    }
    _device = [dev retain];
    _requestedLength = length;
    _options = options;

    uint32_t boFlags = 0u;
    if ((options & MTLResourceCPUCacheModeWriteCombined) != 0u) {
        boFlags |= MTK_MALI_BO_FLAG_WRITE_COMBINE;
    }
    const MTLStorageMode sm = (options & MTLResourceStorageModeMask) >> MTLResourceStorageModeShift;
    const bool mapCpu = (sm != MTLStorageModePrivate);

    [_device lockKernel];
    const int rc = mali_kc_alloc_bo([_device kernelClient], (uint64_t)length, 0u,
                                    boFlags, mapCpu, &_bo);
    [_device unlockKernel];
    if (rc != 0) {
        [self release];
        return nil;
    }
    if (bytes && _bo.is_mapped && _bo.cpu_addr != 0u) {
        memcpy((void *)(uintptr_t)_bo.cpu_addr, bytes, length);
        if ((boFlags & MTK_MALI_BO_FLAG_WRITE_COMBINE) == 0u) {
            [_device lockKernel];
            (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_GPU,
                               0u, _bo.handle, 0u, _bo.size_bytes, NULL);
            [_device unlockKernel];
        }
    }
    return self;
}

- (void)dealloc {
    if (_device && _bo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_free_bo([_device kernelClient], &_bo);
        [_device unlockKernel];
    }
    [_label release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    if (n && (strcmp(n, "MTLBuffer") == 0 || strcmp(n, "MTLResource") == 0)) {
        return YES;
    }
    return [super conformsToProtocol:p];
}

- (const MaliMappedBo *)boInfo { return &_bo; }
- (void *)contents { return _bo.is_mapped ? (void *)(uintptr_t)_bo.cpu_addr : NULL; }
- (NSUInteger)length { return _requestedLength; }
- (uint64_t)gpuAddress { return _bo.gpu_iova; }
- (id)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label {
    if (_label != label) {
        [_label release];
        _label = [label copy];
    }
}
- (MTLStorageMode)storageMode {
    return (_options & MTLResourceStorageModeMask) >> MTLResourceStorageModeShift;
}
- (MTLCPUCacheMode)cpuCacheMode {
    return (_options & MTLResourceCPUCacheModeWriteCombined) ? MTLCPUCacheModeWriteCombined
                                                             : MTLCPUCacheModeDefaultCache;
}
- (MTLResourceOptions)resourceOptions { return _options; }

- (void)didModifyRange:(NSRange)range {
    if (!_device || _bo.handle == 0u || range.length == 0u) {
        return;
    }
    const uint64_t start = (uint64_t)range.location & ~UINT64_C(4095);
    const uint64_t end = ((uint64_t)range.location + (uint64_t)range.length + UINT64_C(4095)) &
                         ~UINT64_C(4095);
    uint64_t len = (end > _bo.size_bytes) ? (_bo.size_bytes - start) : (end - start);
    if (start < _bo.size_bytes && len > 0u) {
        [_device lockKernel];
        (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_GPU,
                           0u, _bo.handle, start, len, NULL);
        [_device unlockKernel];
    }
}

- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)desc
                        offset:(NSUInteger)offset
                   bytesPerRow:(NSUInteger)bytesPerRow {
    return [[NativeMaliTexture alloc] initWithBuffer:self
                                          descriptor:desc
                                              offset:offset
                                         bytesPerRow:bytesPerRow];
}

@end

@implementation NativeMaliTexture

- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(MTLTextureDescriptor *)desc {
    self = [super init];
    if (!self) {
        return nil;
    }
    if (!dev || !desc) {
        [self release];
        return nil;
    }
    _device = [dev retain];
    _width = [desc width] ? [desc width] : 1u;
    _height = [desc height] ? [desc height] : 1u;
    _depth = [desc depth] ? [desc depth] : 1u;
    _mipmapLevelCount = [desc mipmapLevelCount] ? [desc mipmapLevelCount] : 1u;
    _sampleCount = [desc sampleCount] ? [desc sampleCount] : 1u;
    _arrayLength = [desc arrayLength] ? [desc arrayLength] : 1u;
    _pixelFormat = [desc pixelFormat];
    _textureType = [desc textureType];
    _usage = [desc usage];
    _storageMode = [desc storageMode];
    _cpuCacheMode = [desc cpuCacheMode];
    _resourceOptions = [desc resourceOptions];

    const NSUInteger bpp = bytesPerPixelForFormat(_pixelFormat);
    _bytesPerRow = ((_width * bpp) + 63u) & ~(NSUInteger)63u;
    const uint64_t totalBytes = (uint64_t)_bytesPerRow * (uint64_t)_height * (uint64_t)_depth;
    if (totalBytes == 0u || totalBytes > MTK_MALI_MAX_BO_BYTES) {
        [self release];
        return nil;
    }
    const bool mapCpu = (_storageMode != MTLStorageModePrivate);
    uint32_t boFlags = (_cpuCacheMode == MTLCPUCacheModeWriteCombined)
                           ? MTK_MALI_BO_FLAG_WRITE_COMBINE
                           : 0u;

    [_device lockKernel];
    const int rc = mali_kc_alloc_bo([_device kernelClient], totalBytes, 64u,
                                    boFlags, mapCpu, &_bo);
    [_device unlockKernel];
    if (rc != 0) {
        [self release];
        return nil;
    }
    _ownsBo = YES;
    return self;
}

- (id)initWithDevice:(NativeMaliDevice *)dev
          descriptor:(MTLTextureDescriptor *)desc
           iosurface:(IOSurfaceRef)surface
               plane:(NSUInteger)plane {
    self = [super init];
    if (!self) {
        return nil;
    }
    if (!dev || !desc || !surface) {
        [self release];
        return nil;
    }
    _device = [dev retain];
    _iosurface = (IOSurfaceRef)CFRetain(surface);
    _iosurfacePlane = plane;
    _width = [desc width] ? [desc width] : (NSUInteger)IOSurfaceGetWidth(surface);
    _height = [desc height] ? [desc height] : (NSUInteger)IOSurfaceGetHeight(surface);
    _depth = 1u;
    _mipmapLevelCount = 1u;
    _sampleCount = 1u;
    _arrayLength = 1u;
    _pixelFormat = [desc pixelFormat];
    _textureType = [desc textureType];
    _usage = [desc usage];
    _storageMode = MTLStorageModeShared;
    _cpuCacheMode = MTLCPUCacheModeDefaultCache;
    _resourceOptions = 0u;

    size_t bpr = IOSurfaceGetBytesPerRowOfPlane(surface, (size_t)plane);
    if (bpr == 0u) {
        bpr = IOSurfaceGetBytesPerRow(surface);
    }
    _bytesPerRow = (NSUInteger)bpr;

    void *base = IOSurfaceGetBaseAddress(surface);
    const size_t allocSize = IOSurfaceGetAllocSize(surface);
    const uint32_t surfId = IOSurfaceGetID(surface);
    if (!base || allocSize == 0u) {
        [self release];
        return nil;
    }
    void *planeBase = IOSurfaceGetBaseAddressOfPlane(surface, (size_t)plane);
    if (planeBase && (uintptr_t)planeBase >= (uintptr_t)base) {
        _bufferOffset = (NSUInteger)((uintptr_t)planeBase - (uintptr_t)base);
    }

    [_device lockKernel];
    const int rc = mali_kc_import_iosurface([_device kernelClient], surfId,
                                            (uint64_t)(uintptr_t)base,
                                            (uint64_t)allocSize, 0u, &_bo);
    [_device unlockKernel];
    if (rc != 0) {
        [self release];
        return nil;
    }
    _ownsBo = YES;
    return self;
}

- (id)initWithBuffer:(NativeMaliBuffer *)buffer
          descriptor:(MTLTextureDescriptor *)desc
              offset:(NSUInteger)offset
         bytesPerRow:(NSUInteger)bytesPerRow {
    self = [super init];
    if (!self) {
        return nil;
    }
    if (!buffer || !desc || bytesPerRow == 0u) {
        [self release];
        return nil;
    }
    _backingBuffer = [buffer retain];
    _device = [[buffer device] retain];
    _bo = *[buffer boInfo];
    _ownsBo = NO;
    _bufferOffset = offset;
    _bytesPerRow = bytesPerRow;
    _width = [desc width] ? [desc width] : 1u;
    _height = [desc height] ? [desc height] : 1u;
    _depth = 1u;
    _mipmapLevelCount = 1u;
    _sampleCount = 1u;
    _arrayLength = 1u;
    _pixelFormat = [desc pixelFormat];
    _textureType = [desc textureType];
    _usage = [desc usage];
    _storageMode = [buffer storageMode];
    _cpuCacheMode = [buffer cpuCacheMode];
    _resourceOptions = [buffer resourceOptions];
    return self;
}

- (void)dealloc {
    if (_ownsBo && _device && _bo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_free_bo([_device kernelClient], &_bo);
        [_device unlockKernel];
    }
    if (_iosurface) {
        CFRelease(_iosurface);
        _iosurface = NULL;
    }
    [_backingBuffer release];
    [_label release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    if (n && (strcmp(n, "MTLTexture") == 0 || strcmp(n, "MTLResource") == 0)) {
        return YES;
    }
    return [super conformsToProtocol:p];
}

- (uint64_t)boHandle { return _bo.handle; }
- (uint64_t)gpuAddress { return _bo.gpu_iova + (uint64_t)_bufferOffset; }
- (void *)cpuBaseAddress {
    if (_bo.cpu_addr == 0u) {
        return NULL;
    }
    return (void *)(uintptr_t)(_bo.cpu_addr + (uint64_t)_bufferOffset);
}
- (NSUInteger)width { return _width; }
- (NSUInteger)height { return _height; }
- (NSUInteger)depth { return _depth; }
- (NSUInteger)bytesPerRow { return _bytesPerRow; }
- (MTLPixelFormat)pixelFormat { return _pixelFormat; }
- (MTLTextureType)textureType { return _textureType; }
- (NSUInteger)mipmapLevelCount { return _mipmapLevelCount; }
- (NSUInteger)sampleCount { return _sampleCount; }
- (NSUInteger)arrayLength { return _arrayLength; }
- (MTLTextureUsage)usage { return _usage; }
- (IOSurfaceRef)iosurface { return _iosurface; }
- (NSUInteger)iosurfacePlane { return _iosurfacePlane; }
- (id)buffer { return _backingBuffer; }
- (NSUInteger)bufferOffset { return _bufferOffset; }
- (NSUInteger)bufferBytesPerRow { return _bytesPerRow; }
- (id)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label {
    if (_label != label) {
        [_label release];
        _label = [label copy];
    }
}

- (void)replaceRegion:(MTLRegion)region
          mipmapLevel:(NSUInteger)level
            withBytes:(const void *)pixelBytes
          bytesPerRow:(NSUInteger)bytesPerRow {
    (void)level;
    uint8_t *dstBase = (uint8_t *)[self cpuBaseAddress];
    if (!dstBase || !pixelBytes || region.size.width == 0u || region.size.height == 0u) {
        return;
    }
    const NSUInteger bpp = bytesPerPixelForFormat(_pixelFormat);
    const NSUInteger rowCopy = region.size.width * bpp;
    const uint8_t *src = (const uint8_t *)pixelBytes;
    for (NSUInteger y = 0u; y < region.size.height; ++y) {
        const NSUInteger dy = region.origin.y + y;
        if (dy >= _height) {
            break;
        }
        uint8_t *dstRow = dstBase + dy * _bytesPerRow + region.origin.x * bpp;
        memcpy(dstRow, src + y * bytesPerRow, rowCopy);
    }
    if (_iosurface) {
        (void)IOSurfaceLock(_iosurface, 0u, NULL);
        (void)IOSurfaceUnlock(_iosurface, 0u, NULL);
    }
    if (_device && _bo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_GPU,
                           0u, _bo.handle, 0u, _bo.size_bytes, NULL);
        [_device unlockKernel];
    }
}

- (void)getBytes:(void *)pixelBytes
     bytesPerRow:(NSUInteger)bytesPerRow
      fromRegion:(MTLRegion)region
     mipmapLevel:(NSUInteger)level {
    (void)level;
    const uint8_t *srcBase = (const uint8_t *)[self cpuBaseAddress];
    if (!srcBase || !pixelBytes || region.size.width == 0u || region.size.height == 0u) {
        return;
    }
    if (_device && _bo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_CPU,
                           0u, _bo.handle, 0u, _bo.size_bytes, NULL);
        [_device unlockKernel];
    }
    const NSUInteger bpp = bytesPerPixelForFormat(_pixelFormat);
    const NSUInteger rowCopy = region.size.width * bpp;
    uint8_t *dst = (uint8_t *)pixelBytes;
    for (NSUInteger y = 0u; y < region.size.height; ++y) {
        const NSUInteger sy = region.origin.y + y;
        if (sy >= _height) {
            break;
        }
        const uint8_t *srcRow = srcBase + sy * _bytesPerRow + region.origin.x * bpp;
        memcpy(dst + y * bytesPerRow, srcRow, rowCopy);
    }
}

@end

@implementation NativeMaliFunction

static NSUInteger valhallStageToMtlFunctionType(uint32_t stage) {
    switch (stage) {
        case VALHALL_STAGE_VERTEX:   return MTLFunctionTypeVertex;
        case VALHALL_STAGE_FRAGMENT: return MTLFunctionTypeFragment;
        case VALHALL_STAGE_COMPUTE:  return MTLFunctionTypeKernel;
        default:                     return 0u;
    }
}

- (id)initWithDevice:(NativeMaliDevice *)dev
                name:(NSString *)name
                type:(NSUInteger)type
            compiled:(const ValhallCompiledShader *)compiled {
    self = [super init];
    if (!self) {
        return nil;
    }
    _device = [dev retain];
    _name = [name copy];
    _functionType = type;
    if (compiled && compiled->binary_data && compiled->binary_bytes > 0u) {
        _compiled = *compiled;
        _compiled.binary_data = NULL;
        _compiled.secondary_binary_data = NULL;
        _compiled.owns_binary_buffers = false;
        if (_functionType == 0u) {
            _functionType = valhallStageToMtlFunctionType(compiled->stage);
        }
        [_device lockKernel];
        const int rc = mali_kc_alloc_bo([_device kernelClient], compiled->binary_bytes, 128u,
                                        MTK_MALI_BO_FLAG_EXEC | MTK_MALI_BO_FLAG_READONLY,
                                        true, &_codeBo);
        [_device unlockKernel];
        if (rc == 0 && _codeBo.is_mapped && _codeBo.cpu_addr != 0u) {
            memcpy((void *)(uintptr_t)_codeBo.cpu_addr,
                   compiled->binary_data, compiled->binary_bytes);
            [_device lockKernel];
            (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_GPU,
                               0u, _codeBo.handle, 0u, _codeBo.size_bytes, NULL);
            [_device unlockKernel];
            _hasCompiled = YES;
        }
        if (_hasCompiled && compiled->secondary_binary_data &&
            compiled->secondary_binary_bytes > 0u) {
            [_device lockKernel];
            const int rc2 = mali_kc_alloc_bo([_device kernelClient],
                                             compiled->secondary_binary_bytes, 128u,
                                             MTK_MALI_BO_FLAG_EXEC | MTK_MALI_BO_FLAG_READONLY,
                                             true, &_secCodeBo);
            [_device unlockKernel];
            if (rc2 == 0 && _secCodeBo.is_mapped && _secCodeBo.cpu_addr != 0u) {
                memcpy((void *)(uintptr_t)_secCodeBo.cpu_addr,
                       compiled->secondary_binary_data, compiled->secondary_binary_bytes);
                [_device lockKernel];
                (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_BO_TO_GPU,
                                   0u, _secCodeBo.handle, 0u, _secCodeBo.size_bytes, NULL);
                [_device unlockKernel];
                _hasSecCode = YES;
            }
        }
    }
    return self;
}

- (void)dealloc {
    if (_device && _secCodeBo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_free_bo([_device kernelClient], &_secCodeBo);
        [_device unlockKernel];
    }
    if (_device && _codeBo.handle != 0u) {
        [_device lockKernel];
        (void)mali_kc_free_bo([_device kernelClient], &_codeBo);
        [_device unlockKernel];
    }
    [_name release];
    [_label release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLFunction") == 0) ? YES : [super conformsToProtocol:p];
}
- (uint64_t)shaderBinaryIova { return _hasCompiled ? _codeBo.gpu_iova : 0u; }
- (uint64_t)secondaryBinaryIova { return _hasSecCode ? _secCodeBo.gpu_iova : 0u; }
- (BOOL)hasCompiledBinary { return _hasCompiled; }
- (BOOL)hasSecondaryBinary { return _hasSecCode; }
- (const ValhallCompiledShader *)compiledInfo { return &_compiled; }
- (id)device { return _device; }
- (NSString *)name { return _name; }
- (NSUInteger)functionType { return _functionType; }
@end

@implementation NativeMaliLibrary

- (id)initWithDevice:(NativeMaliDevice *)dev
                data:(const void *)bytes
              length:(size_t)len
            isSource:(BOOL)isSource {
    self = [super init];
    if (!self) {
        return nil;
    }
    _device = [dev retain];
    _isSource = isSource;
    if (bytes && len > 0u) {
        _blob = (uint8_t *)malloc(len + 1u);
        if (!_blob) {
            [self release];
            return nil;
        }
        memcpy(_blob, bytes, len);
        _blob[len] = 0u;
        _blobLen = len;
        if (!isSource && air_mtlb_parse(_blob, _blobLen, &_mtlb) == 0) {
            _hasMtlb = YES;
        }
    }
    return self;
}

- (void)dealloc {
    if (_blob) {
        free(_blob);
        _blob = NULL;
    }
    [_label release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLLibrary") == 0) ? YES : [super conformsToProtocol:p];
}

- (NSArray *)functionNames {
    if (_hasMtlb && _mtlb.function_count > 0u) {
        const uint32_t cap = (_mtlb.function_count > 512u) ? 512u : _mtlb.function_count;
        id *objs = (id *)calloc(cap, sizeof(id));
        if (!objs) {
            return [NSArray arrayWithObjects:NULL count:0u];
        }
        uint32_t cnt = 0u;
        for (uint32_t i = 0u; i < cap; ++i) {
            AirFunctionInfo fnInfo;
            if (air_mtlb_get_function(&_mtlb, i, &fnInfo) == 0 && fnInfo.name) {
                NSString *s = [NSString stringWithUTF8String:fnInfo.name];
                if (s) {
                    objs[cnt++] = s;
                }
            }
        }
        NSArray *arr = [NSArray arrayWithObjects:objs count:cnt];
        free(objs);
        return arr;
    }
    static const char *const kBuiltins[7] = {
        "solid_2d_vertex", "solid_2d_fragment",
        "textured_quad_vertex", "textured_quad_fragment",
        "tile_store_fragment", "compute_fill_u32", "compute_copy_2d"
    };
    id objs[7];
    for (uint32_t i = 0u; i < 7u; ++i) {
        objs[i] = [NSString stringWithUTF8String:kBuiltins[i]];
    }
    return [NSArray arrayWithObjects:objs count:7u];
}

- (id)newFunctionWithName:(NSString *)functionName {
    if (!functionName) {
        return nil;
    }
    ensureDefaultValhallCompiler();

    ValhallCompiledShader compiled;
    memset(&compiled, 0, sizeof(compiled));
    BOOL ok = NO;
    NSUInteger fnType = 0u;
    uint32_t stageHint = VALHALL_STAGE_FRAGMENT;
    const char *entry = [functionName UTF8String];

    if (entry) {
        if (_hasMtlb) {
            AirFunctionInfo fnInfo;
            if (air_mtlb_find_function(&_mtlb, entry, &fnInfo) != 0) {
                return nil;
            }
            if (fnInfo.type == AIR_FUNC_TYPE_VERTEX) {
                stageHint = VALHALL_STAGE_VERTEX;
                fnType = MTLFunctionTypeVertex;
            } else if (fnInfo.type == AIR_FUNC_TYPE_FRAGMENT) {
                stageHint = VALHALL_STAGE_FRAGMENT;
                fnType = MTLFunctionTypeFragment;
            } else if (fnInfo.type == AIR_FUNC_TYPE_KERNEL) {
                stageHint = VALHALL_STAGE_COMPUTE;
                fnType = MTLFunctionTypeKernel;
            } else if (fnInfo.type == AIR_FUNC_TYPE_VISIBLE) {
                fnType = MTLFunctionTypeVisible;
            }
        } else if (air_ascii_contains_ci(entry, "vert") || air_ascii_contains_ci(entry, "_vs")) {
            stageHint = VALHALL_STAGE_VERTEX;
        } else if (air_ascii_contains_ci(entry, "compute") ||
                   air_ascii_contains_ci(entry, "kernel") ||
                   air_ascii_contains_ci(entry, "fill") ||
                   air_ascii_contains_ci(entry, "copy")) {
            stageHint = VALHALL_STAGE_COMPUTE;
        }

        if (!_isSource && gValhallCompiler.compile_air_bitcode) {
            ok = (gValhallCompiler.compile_air_bitcode(gValhallCompiler.ctx, _blob, _blobLen,
                                                       entry, stageHint, &compiled) == 0);
        } else if (_isSource && gValhallCompiler.compile_msl_source) {
            ok = (gValhallCompiler.compile_msl_source(gValhallCompiler.ctx,
                                                      (const char *)_blob, _blobLen,
                                                      entry, stageHint, &compiled) == 0);
        }
    }
    NativeMaliFunction *fn = [[NativeMaliFunction alloc] initWithDevice:_device
                                                                   name:functionName
                                                                   type:fnType
                                                               compiled:(ok ? &compiled : NULL)];
    if (ok && gValhallCompiler.free_shader) {
        gValhallCompiler.free_shader(gValhallCompiler.ctx, &compiled);
    }
    return fn;
}

- (id)device { return _device; }
@end

@implementation NativeMaliRenderPipelineState
- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(MTLRenderPipelineDescriptor *)desc {
    self = [super init];
    if (!self) return nil;
    _device = [dev retain];
    _vertexFunc = [[desc vertexFunction] retain];
    _fragmentFunc = [[desc fragmentFunction] retain];
    _label = [[desc label] copy];
    _colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    _blendingEnabled = NO;
    if ([desc respondsToSelector:@selector(colorAttachments)]) {
        MTLRenderPipelineColorAttachmentDescriptorArray *atts = [desc colorAttachments];
        MTLRenderPipelineColorAttachmentDescriptor *att0 =
            atts ? [atts objectAtIndexedSubscript:0u] : nil;
        if (att0) {
            if ([att0 respondsToSelector:@selector(pixelFormat)]) {
                const MTLPixelFormat pf = [att0 pixelFormat];
                if (pf != MTLPixelFormatInvalid) {
                    _colorPixelFormat = pf;
                }
            }
            if ([att0 respondsToSelector:@selector(isBlendingEnabled)]) {
                _blendingEnabled = [att0 isBlendingEnabled];
            }
        }
    }
    return self;
}
- (void)dealloc {
    [_vertexFunc release];
    [_fragmentFunc release];
    [_label release];
    [_device release];
    [super dealloc];
}
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLRenderPipelineState") == 0) ? YES : [super conformsToProtocol:p];
}
- (NativeMaliFunction *)vertexFunction { return _vertexFunc; }
- (NativeMaliFunction *)fragmentFunction { return _fragmentFunc; }
- (BOOL)isBlendingEnabled { return _blendingEnabled; }
- (MTLPixelFormat)colorPixelFormat { return _colorPixelFormat; }
- (id)device { return _device; }
- (NSString *)label { return _label; }
@end

@implementation NativeMaliComputePipelineState
- (id)initWithDevice:(NativeMaliDevice *)dev function:(NativeMaliFunction *)fn label:(NSString *)label {
    self = [super init];
    if (!self) return nil;
    _device = [dev retain];
    _computeFunc = [fn retain];
    _label = [label copy];
    return self;
}
- (void)dealloc {
    [_computeFunc release];
    [_label release];
    [_device release];
    [super dealloc];
}
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLComputePipelineState") == 0) ? YES : [super conformsToProtocol:p];
}
- (NativeMaliFunction *)computeFunction { return _computeFunc; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return VALHALL_MAX_WG_SIZE; }
- (NSUInteger)threadExecutionWidth { return 16u; /* Valhall Gen 1 warp width = 16 lanes */ }
- (id)device { return _device; }
- (NSString *)label { return _label; }
@end

@implementation NativeMaliDepthStencilState
- (id)initWithDevice:(NativeMaliDevice *)dev {
    self = [super init];
    if (self) _device = [dev retain];
    return self;
}
- (void)dealloc { [_label release]; [_device release]; [super dealloc]; }
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLDepthStencilState") == 0) ? YES : [super conformsToProtocol:p];
}
- (id)device { return _device; }
@end

@implementation NativeMaliSamplerState
- (id)initWithDevice:(NativeMaliDevice *)dev descriptor:(id)desc {
    self = [super init];
    if (self) {
        _device = [dev retain];
        _nearestFilter = NO;
        _clampToEdge = YES;
        if (desc) {
            if ([desc respondsToSelector:@selector(minFilter)]) {
                _nearestFilter = ([(MTLSamplerDescriptor *)desc minFilter] == 0u);
            }
            if ([desc respondsToSelector:@selector(sAddressMode)]) {
                _clampToEdge = ([(MTLSamplerDescriptor *)desc sAddressMode] == 0u);
            }
        }
    }
    return self;
}
- (void)dealloc { [_label release]; [_device release]; [super dealloc]; }
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLSamplerState") == 0) ? YES : [super conformsToProtocol:p];
}
- (BOOL)nearestFilter { return _nearestFilter; }
- (BOOL)clampToEdge { return _clampToEdge; }
- (id)device { return _device; }
@end

@implementation NativeMaliFence
- (id)initWithDevice:(NativeMaliDevice *)dev {
    self = [super init];
    if (self) _device = [dev retain];
    return self;
}
- (void)dealloc { [_label release]; [_device release]; [super dealloc]; }
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLFence") == 0) ? YES : [super conformsToProtocol:p];
}
- (id)device { return _device; }
@end

@implementation NativeMaliEvent
- (id)initWithDevice:(NativeMaliDevice *)dev {
    self = [super init];
    if (self) _device = [dev retain];
    return self;
}
- (void)dealloc { [_label release]; [_device release]; [super dealloc]; }
- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLEvent") == 0) ? YES : [super conformsToProtocol:p];
}
- (id)device { return _device; }
- (uint64_t)signaledValue { return _signaledValue; }
- (void)setSignaledValue:(uint64_t)v { _signaledValue = v; }
@end

@implementation NativeMaliBlitCommandEncoder

- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb {
    self = [super init];
    if (self) {
        _cmdBuf = [cb retain];
    }
    return self;
}

- (void)dealloc {
    [_label release];
    [_cmdBuf release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    if (n && (strcmp(n, "MTLBlitCommandEncoder") == 0 ||
              strcmp(n, "MTLCommandEncoder") == 0)) {
        return YES;
    }
    return [super conformsToProtocol:p];
}

- (void)copyFromBuffer:(NativeMaliBuffer *)src
          sourceOffset:(NSUInteger)srcOffset
              toBuffer:(NativeMaliBuffer *)dst
     destinationOffset:(NSUInteger)dstOffset
                  size:(NSUInteger)size {
    if (_ended || !src || !dst || size == 0u) {
        return;
    }
    uint8_t *sp = (uint8_t *)[src contents];
    uint8_t *dp = (uint8_t *)[dst contents];
    if (sp && dp && srcOffset + size <= [src length] && dstOffset + size <= [dst length]) {
        memcpy(dp + dstOffset, sp + srcOffset, size);
        [_cmdBuf noteOutputBoHandle:[dst boInfo]->handle];
    }
}

- (void)fillBuffer:(NativeMaliBuffer *)buffer range:(NSRange)range value:(uint8_t)value {
    if (_ended || !buffer || range.length == 0u) {
        return;
    }
    uint8_t *dp = (uint8_t *)[buffer contents];
    if (dp && range.location + range.length <= [buffer length]) {
        memset(dp + range.location, (int)value, range.length);
        [_cmdBuf noteOutputBoHandle:[buffer boInfo]->handle];
    }
}

- (void)copyFromTexture:(NativeMaliTexture *)src
            sourceSlice:(NSUInteger)srcSlice
            sourceLevel:(NSUInteger)srcLevel
           sourceOrigin:(MTLOrigin)srcOrigin
             sourceSize:(MTLSize)srcSize
              toTexture:(NativeMaliTexture *)dst
       destinationSlice:(NSUInteger)dstSlice
       destinationLevel:(NSUInteger)dstLevel
      destinationOrigin:(MTLOrigin)dstOrigin {
    (void)srcSlice; (void)srcLevel; (void)dstSlice; (void)dstLevel;
    if (_ended || !src || !dst || srcSize.width == 0u || srcSize.height == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)[src cpuBaseAddress];
    uint8_t *dp = (uint8_t *)[dst cpuBaseAddress];
    if (!sp || !dp) {
        return;
    }
    const NSUInteger bpp = bytesPerPixelForFormat([src pixelFormat]);
    const NSUInteger rowBytes = srcSize.width * bpp;
    for (NSUInteger y = 0u; y < srcSize.height; ++y) {
        if (srcOrigin.y + y >= [src height] || dstOrigin.y + y >= [dst height]) {
            break;
        }
        memcpy(dp + (dstOrigin.y + y) * [dst bytesPerRow] + dstOrigin.x * bpp,
               sp + (srcOrigin.y + y) * [src bytesPerRow] + srcOrigin.x * bpp,
               rowBytes);
    }
    [_cmdBuf noteOutputBoHandle:[dst boHandle]];
}

- (void)copyFromBuffer:(NativeMaliBuffer *)src
          sourceOffset:(NSUInteger)srcOffset
     sourceBytesPerRow:(NSUInteger)srcBpr
   sourceBytesPerImage:(NSUInteger)srcBpi
            sourceSize:(MTLSize)srcSize
             toTexture:(NativeMaliTexture *)dst
      destinationSlice:(NSUInteger)dstSlice
      destinationLevel:(NSUInteger)dstLevel
     destinationOrigin:(MTLOrigin)dstOrigin {
    (void)srcBpi; (void)dstSlice; (void)dstLevel;
    if (_ended || !src || !dst || srcSize.width == 0u || srcSize.height == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)[src contents];
    uint8_t *dp = (uint8_t *)[dst cpuBaseAddress];
    if (!sp || !dp) {
        return;
    }
    const NSUInteger bpp = bytesPerPixelForFormat([dst pixelFormat]);
    const NSUInteger rowBytes = srcSize.width * bpp;
    for (NSUInteger y = 0u; y < srcSize.height; ++y) {
        if (dstOrigin.y + y >= [dst height]) {
            break;
        }
        memcpy(dp + (dstOrigin.y + y) * [dst bytesPerRow] + dstOrigin.x * bpp,
               sp + srcOffset + y * srcBpr, rowBytes);
    }
    [_cmdBuf noteOutputBoHandle:[dst boHandle]];
}

- (void)copyFromTexture:(NativeMaliTexture *)src
            sourceSlice:(NSUInteger)srcSlice
            sourceLevel:(NSUInteger)srcLevel
           sourceOrigin:(MTLOrigin)srcOrigin
             sourceSize:(MTLSize)srcSize
               toBuffer:(NativeMaliBuffer *)dst
      destinationOffset:(NSUInteger)dstOffset
 destinationBytesPerRow:(NSUInteger)dstBpr
destinationBytesPerImage:(NSUInteger)dstBpi {
    (void)srcSlice; (void)srcLevel; (void)dstBpi;
    if (_ended || !src || !dst || srcSize.width == 0u || srcSize.height == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)[src cpuBaseAddress];
    uint8_t *dp = (uint8_t *)[dst contents];
    if (!sp || !dp) {
        return;
    }
    const NSUInteger bpp = bytesPerPixelForFormat([src pixelFormat]);
    const NSUInteger rowBytes = srcSize.width * bpp;
    for (NSUInteger y = 0u; y < srcSize.height; ++y) {
        if (srcOrigin.y + y >= [src height]) {
            break;
        }
        memcpy(dp + dstOffset + y * dstBpr,
               sp + (srcOrigin.y + y) * [src bytesPerRow] + srcOrigin.x * bpp, rowBytes);
    }
    [_cmdBuf noteOutputBoHandle:[dst boInfo]->handle];
}

- (void)synchronizeResource:(id)resource {
    if (_ended || !resource) {
        return;
    }
    if ([resource respondsToSelector:@selector(boHandle)]) {
        [_cmdBuf noteOutputBoHandle:[(NativeMaliTexture *)resource boHandle]];
    } else if ([resource respondsToSelector:@selector(boInfo)]) {
        [_cmdBuf noteOutputBoHandle:[(NativeMaliBuffer *)resource boInfo]->handle];
    }
}

- (void)endEncoding {
    if (_ended) {
        return;
    }
    _ended = YES;
    /* Emit a real Valhall v9 CACHE_FLUSH + WRITE_VALUE completion marker on JS1
     * so GPU caches and fences stay strictly ordered across blit boundaries. */
    NativeMaliDevice *dev = [_cmdBuf device];
    MaliMappedBo cmdBo;
    memset(&cmdBo, 0, sizeof(cmdBo));
    [dev lockKernel];
    const int rc = mali_kc_alloc_bo([dev kernelClient], 4096u, 128u, 0u, true, &cmdBo);
    [dev unlockKernel];
    if (rc == 0 && cmdBo.is_mapped && cmdBo.cpu_addr != 0u) {
        uint8_t *base = (uint8_t *)(uintptr_t)cmdBo.cpu_addr;
        memset(base, 0, 4096u);
        ValhallCacheFlushJob cf;
        ValhallWriteValueJob wv;
        valhall_emit_cache_flush_job(&cf, 1u, 0u, cmdBo.gpu_iova + 0x80u, true, true);
        valhall_emit_write_value_job(&wv, 2u, 1u, 0u, cmdBo.gpu_iova + 0x200u,
                                     VALHALL_WV_CYCLES, 0u);
        memcpy(base + 0x00u, &cf, sizeof(cf));
        memcpy(base + 0x80u, &wv, sizeof(wv));

        MaliRecordedJob rec;
        memset(&rec, 0, sizeof(rec));
        rec.js_slot = 1u;
        rec.flags = MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_INVAL_BO;
        rec.head_iova = cmdBo.gpu_iova;
        rec.target_bo_handle = cmdBo.handle;
        rec.cmd_bo = cmdBo;
        rec.owns_cmd_bo = YES;
        if (![_cmdBuf appendRecordedJob:&rec]) {
            [dev lockKernel];
            (void)mali_kc_free_bo([dev kernelClient], &cmdBo);
            [dev unlockKernel];
        }
    }
}

@end

@implementation NativeMaliComputeCommandEncoder

- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb {
    self = [super init];
    if (self) {
        _cmdBuf = [cb retain];
    }
    return self;
}

- (void)dealloc {
    for (uint32_t i = 0u; i < 16u; ++i) {
        [_buffers[i] release];
        [_textures[i] release];
    }
    [_pipeline release];
    [_label release];
    [_cmdBuf release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    if (n && (strcmp(n, "MTLComputeCommandEncoder") == 0 ||
              strcmp(n, "MTLCommandEncoder") == 0)) {
        return YES;
    }
    return [super conformsToProtocol:p];
}

- (void)setComputePipelineState:(NativeMaliComputePipelineState *)state {
    if (_pipeline != state) {
        [_pipeline release];
        _pipeline = [state retain];
    }
}

- (void)setBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_buffers[index] release];
        _buffers[index] = [buffer retain];
        _bufferOffsets[index] = offset;
    }
}

- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index >= 16u || !bytes || length == 0u) {
        return;
    }
    NativeMaliBuffer *tmp = [[NativeMaliBuffer alloc] initWithDevice:[_cmdBuf device]
                                                              length:length
                                                             options:0u
                                                        initialBytes:bytes];
    if (tmp) {
        [self setBuffer:tmp offset:0u atIndex:index];
        [tmp release];
    }
}

- (void)setTexture:(NativeMaliTexture *)texture atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_textures[index] release];
        _textures[index] = [texture retain];
    }
}

- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid
       threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    if (_ended || !_pipeline) {
        return;
    }
    NativeMaliFunction *fn = [_pipeline computeFunction];
    if (!fn || ![fn hasCompiledBinary]) {
        /* Phase-4 Valhall AIR->NIR->Valhall shader compiler hook not attached yet. */
        [_cmdBuf failWithCode:-4001 message:"Compute dispatch requires compiled Valhall v9 shader"];
        return;
    }

    NativeMaliDevice *dev = [_cmdBuf device];
    MaliMappedBo cmdBo;
    memset(&cmdBo, 0, sizeof(cmdBo));
    [dev lockKernel];
    const int rc = mali_kc_alloc_bo([dev kernelClient], 4096u, 128u, 0u, true, &cmdBo);
    [dev unlockKernel];
    if (rc != 0 || !cmdBo.is_mapped || cmdBo.cpu_addr == 0u) {
        [_cmdBuf failWithCode:-4002 message:"Failed allocating compute command BO"];
        return;
    }

    uint8_t *base = (uint8_t *)(uintptr_t)cmdBo.cpu_addr;
    memset(base, 0, 4096u);

    /* Pack Valhall v9 Compute descriptors + FAU uniforms:
     *   +0x000: ValhallShaderProgram (32 B, align 32)
     *   +0x040: ValhallLocalStorage  (32 B, align 64)
     *   +0x080: ValhallComputeJob    (128 B, align 128) [JS2 head_iova]
     *   +0x100: FAU push uniforms    (64 B, 8 x 64-bit slots u0..u7) */
    const ValhallCompiledShader *ci = [fn compiledInfo];
    ValhallShaderProgram prog;
    valhall_emit_shader_program(&prog, VALHALL_STAGE_COMPUTE, [fn shaderBinaryIova],
                                ci->preload_mask, ci->reg_32_per_thread);
    memcpy(base + 0x000u, &prog, sizeof(prog));

    ValhallLocalStorage tls;
    memset(&tls, 0, sizeof(tls));
    tls.wls_cfg = 0x1Fu;  /* MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM */
    memcpy(base + 0x040u, &tls, sizeof(tls));

    uint64_t fau[8];
    memset(fau, 0, sizeof(fau));
    uint32_t fauCount = ci->fau_count;

    if (ci->shader_role == VALHALL_SHADER_ROLE_COMPUTE_FILL_U32) {
        const uint64_t dstIova = _buffers[0] ? ([_buffers[0] gpuAddress] + _bufferOffsets[0]) : 0u;
        uint32_t fillVal = 0xFFFFFFFFu;
        uint32_t elemCount = (uint32_t)(threadgroupsPerGrid.width * threadsPerThreadgroup.width);
        if (_buffers[1] && [_buffers[1] contents]) {
            const uint8_t *p = (const uint8_t *)[_buffers[1] contents] + _bufferOffsets[1];
            if ([_buffers[1] length] >= _bufferOffsets[1] + 4u) {
                memcpy(&fillVal, p, 4u);
            }
            if ([_buffers[1] length] >= _bufferOffsets[1] + 8u) {
                memcpy(&elemCount, p + 4u, 4u);
            }
        }
        fau[0] = dstIova;
        fau[1] = (uint64_t)fillVal | ((uint64_t)elemCount << 32);
        fauCount = 2u;
        if (_buffers[0]) {
            [_cmdBuf noteOutputBoHandle:[_buffers[0] boInfo]->handle];
        }
    } else if (ci->shader_role == VALHALL_SHADER_ROLE_COMPUTE_COPY_2D) {
        uint64_t srcIova = 0u, dstIova = 0u;
        uint32_t srcStridePx = 0u, dstStridePx = 0u, copyW = 0u, copyH = 0u;
        if (_textures[0] && _textures[1]) {
            srcIova = [_textures[0] gpuAddress];
            dstIova = [_textures[1] gpuAddress];
            srcStridePx = (uint32_t)([_textures[0] bytesPerRow] / 4u);
            dstStridePx = (uint32_t)([_textures[1] bytesPerRow] / 4u);
            copyW = (uint32_t)[_textures[0] width];
            copyH = (uint32_t)[_textures[0] height];
            [_cmdBuf noteOutputBoHandle:[_textures[1] boHandle]];
        } else {
            if (_buffers[0]) srcIova = [_buffers[0] gpuAddress] + _bufferOffsets[0];
            if (_buffers[1]) {
                dstIova = [_buffers[1] gpuAddress] + _bufferOffsets[1];
                [_cmdBuf noteOutputBoHandle:[_buffers[1] boInfo]->handle];
            }
            copyW = (uint32_t)(threadgroupsPerGrid.width * threadsPerThreadgroup.width);
            copyH = (uint32_t)(threadgroupsPerGrid.height * threadsPerThreadgroup.height);
            srcStridePx = copyW;
            dstStridePx = copyW;
            if (_buffers[2] && [_buffers[2] contents] &&
                [_buffers[2] length] >= _bufferOffsets[2] + 16u) {
                uint32_t params[4];
                memcpy(params, (const uint8_t *)[_buffers[2] contents] + _bufferOffsets[2], 16u);
                srcStridePx = params[0];
                dstStridePx = params[1];
                copyW = params[2];
                copyH = params[3];
            }
        }
        fau[0] = srcIova;
        fau[1] = dstIova;
        fau[2] = (uint64_t)srcStridePx | ((uint64_t)dstStridePx << 32);
        fau[3] = (uint64_t)copyW | ((uint64_t)copyH << 32);
        fauCount = 4u;
    } else {
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (_buffers[i]) {
                fau[i] = [_buffers[i] gpuAddress] + _bufferOffsets[i];
                [_cmdBuf noteOutputBoHandle:[_buffers[i] boInfo]->handle];
            }
        }
        if (fauCount == 0u) {
            fauCount = 4u;
        }
    }
    memcpy(base + 0x100u, fau, sizeof(fau));

    ValhallComputeJob cjob;
    valhall_emit_compute_job(&cjob, 1u, 0u, 0u,
                             (uint32_t)threadsPerThreadgroup.width,
                             (uint32_t)threadsPerThreadgroup.height,
                             (uint32_t)threadsPerThreadgroup.depth,
                             (uint32_t)threadgroupsPerGrid.width,
                             (uint32_t)threadgroupsPerGrid.height,
                             (uint32_t)threadgroupsPerGrid.depth,
                             cmdBo.gpu_iova + 0x000u,
                             0u,
                             cmdBo.gpu_iova + 0x040u,
                             cmdBo.gpu_iova + 0x100u,
                             fauCount);
    memcpy(base + 0x080u, &cjob, sizeof(cjob));

    MaliRecordedJob rec;
    memset(&rec, 0, sizeof(rec));
    rec.js_slot = 2u;  /* JS2: compute slot */
    rec.flags = MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2;
    rec.head_iova = cmdBo.gpu_iova + 0x080u;
    rec.target_bo_handle = cmdBo.handle;
    rec.cmd_bo = cmdBo;
    rec.owns_cmd_bo = YES;
    if (![_cmdBuf appendRecordedJob:&rec]) {
        [dev lockKernel];
        (void)mali_kc_free_bo([dev kernelClient], &cmdBo);
        [dev unlockKernel];
    }
}

- (void)dispatchThreads:(MTLSize)threadsPerGrid
  threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    MTLSize groups;
    groups.width = threadsPerThreadgroup.width
                       ? (threadsPerGrid.width + threadsPerThreadgroup.width - 1u) /
                             threadsPerThreadgroup.width
                       : 1u;
    groups.height = threadsPerThreadgroup.height
                        ? (threadsPerGrid.height + threadsPerThreadgroup.height - 1u) /
                              threadsPerThreadgroup.height
                        : 1u;
    groups.depth = threadsPerThreadgroup.depth
                       ? (threadsPerGrid.depth + threadsPerThreadgroup.depth - 1u) /
                             threadsPerThreadgroup.depth
                       : 1u;
    [self dispatchThreadgroups:groups threadsPerThreadgroup:threadsPerThreadgroup];
}

- (void)endEncoding { _ended = YES; }
@end

@implementation NativeMaliRenderCommandEncoder

- (id)initWithCommandBuffer:(NativeMaliCommandBuffer *)cb
                 descriptor:(MTLRenderPassDescriptor *)desc {
    self = [super init];
    if (!self) {
        return nil;
    }
    _cmdBuf = [cb retain];
    if (desc) {
        MTLRenderPassColorAttachmentDescriptorArray *atts = [desc colorAttachments];
        MTLRenderPassColorAttachmentDescriptor *att0 =
            atts ? [atts objectAtIndexedSubscript:0u] : nil;
        if (att0) {
            id tex = [att0 texture];
            if (tex) {
                _colorTarget = [tex retain];
                _viewport.width = (double)[_colorTarget width];
                _viewport.height = (double)[_colorTarget height];
                _viewport.zfar = 1.0;
                _scissor.width = [_colorTarget width];
                _scissor.height = [_colorTarget height];
            }
            _colorLoadAction = [att0 loadAction];
            _colorStoreAction = [att0 storeAction];
            _clearColor = [att0 clearColor];
        }
    }
    return self;
}

- (void)dealloc {
    if (_hasRpBo && _rpBo.handle != 0u && _cmdBuf) {
        NativeMaliDevice *dev = [_cmdBuf device];
        if (dev) {
            [dev lockKernel];
            (void)mali_kc_free_bo([dev kernelClient], &_rpBo);
            [dev unlockKernel];
        }
        _hasRpBo = NO;
    }
    for (uint32_t i = 0u; i < 16u; ++i) {
        [_vbufs[i] release];
        [_fbufs[i] release];
        [_ftexs[i] release];
        [_fsamps[i] release];
    }
    [_colorTarget release];
    [_pipeline release];
    [_label release];
    [_cmdBuf release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    if (n && (strcmp(n, "MTLRenderCommandEncoder") == 0 ||
              strcmp(n, "MTLCommandEncoder") == 0)) {
        return YES;
    }
    return [super conformsToProtocol:p];
}

- (void)setRenderPipelineState:(NativeMaliRenderPipelineState *)state {
    if (_pipeline != state) {
        [_pipeline release];
        _pipeline = [state retain];
    }
}
- (void)setDepthStencilState:(NativeMaliDepthStencilState *)state { (void)state; }
- (void)setViewport:(MTLViewport)viewport { _viewport = viewport; }
- (void)setScissorRect:(MTLScissorRect)rect { _scissor = rect; }

- (void)setVertexBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_vbufs[index] release];
        _vbufs[index] = [buffer retain];
        _voffs[index] = offset;
    }
}
- (void)setFragmentBuffer:(NativeMaliBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_fbufs[index] release];
        _fbufs[index] = [buffer retain];
        _foffs[index] = offset;
    }
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index >= 16u || !bytes || length == 0u) return;
    NativeMaliBuffer *tmp = [[NativeMaliBuffer alloc] initWithDevice:[_cmdBuf device]
                                                              length:length options:0u
                                                        initialBytes:bytes];
    if (tmp) { [self setVertexBuffer:tmp offset:0u atIndex:index]; [tmp release]; }
}
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index >= 16u || !bytes || length == 0u) return;
    NativeMaliBuffer *tmp = [[NativeMaliBuffer alloc] initWithDevice:[_cmdBuf device]
                                                              length:length options:0u
                                                        initialBytes:bytes];
    if (tmp) { [self setFragmentBuffer:tmp offset:0u atIndex:index]; [tmp release]; }
}
- (void)setFragmentTexture:(NativeMaliTexture *)texture atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_ftexs[index] release];
        _ftexs[index] = [texture retain];
    }
}
- (void)setFragmentSamplerState:(NativeMaliSamplerState *)sampler atIndex:(NSUInteger)index {
    if (index < 16u) {
        [_fsamps[index] release];
        _fsamps[index] = [sampler retain];
    }
}

/* Shared 32 KiB Render-Pass Descriptor BO layout (links JS1 MALLOC_VERTEX_JOB -> JS0 FRAGMENT_JOB):
 *   +0x0000: ValhallTilerHeap       (32 B,  heap at +0x4000, size 16 KiB)
 *   +0x0040: ValhallTilerContext    (192 B, polygon_list at +0x3000)
 *   +0x0100: ValhallFramebufferDesc (128 B, MFBD pointing at +0x0040)
 *   +0x0180: ValhallRgbRenderTarget (64 B,  RT0 immediately following MFBD)
 *   +0x0200: ValhallFragmentJob     (64 B,  align 128 — JS0 head_iova)
 *   +0x0280: ValhallLocalStorage    (32 B,  align 64)
 *   +0x02C0: ValhallDepthStencilDesc(32 B,  align 32)
 *   +0x0300: Default fullscreen quad VBO (6 x 32 B = 192 B: float4 pos + float2 uv + pad)
 *   +0x0400..+0x2E00: Per-draw 768 B (0x300) blocks (128B-aligned, up to 14 draws)
 *   +0x3000..+0x3FFF: Polygon list (4 KiB)
 *   +0x4000..+0x7FFF: Tiler heap   (16 KiB) */
#define MALI_RP_BO_BYTES        32768u
#define MALI_RP_OFF_HEAP        0x0000u
#define MALI_RP_OFF_TCTX        0x0040u
#define MALI_RP_OFF_MFBD        0x0100u
#define MALI_RP_OFF_RT0         0x0180u
#define MALI_RP_OFF_FRAG_JOB    0x0200u
#define MALI_RP_OFF_TLS         0x0280u
#define MALI_RP_OFF_ZSD         0x02C0u
#define MALI_RP_OFF_DEFAULT_VBO 0x0300u
#define MALI_RP_OFF_DRAW_ARENA  0x0400u
#define MALI_RP_DRAW_STRIDE     0x0300u
#define MALI_RP_OFF_POLY_LIST   0x3000u
#define MALI_RP_OFF_TILER_MEM   0x4000u
#define MALI_RP_TILER_MEM_BYTES 16384u

- (BOOL)ensureRenderPassBo {
    if (_hasRpBo) {
        return YES;
    }
    NativeMaliDevice *dev = [_cmdBuf device];
    memset(&_rpBo, 0, sizeof(_rpBo));
    [dev lockKernel];
    const int rc = mali_kc_alloc_bo([dev kernelClient], MALI_RP_BO_BYTES, 128u, 0u, true, &_rpBo);
    [dev unlockKernel];
    if (rc != 0 || !_rpBo.is_mapped || _rpBo.cpu_addr == 0u) {
        return NO;
    }
    uint8_t *base = (uint8_t *)(uintptr_t)_rpBo.cpu_addr;
    memset(base, 0, MALI_RP_BO_BYTES);

    ValhallTilerHeap heap;
    valhall_emit_tiler_heap(&heap, _rpBo.gpu_iova + MALI_RP_OFF_TILER_MEM, MALI_RP_TILER_MEM_BYTES);
    memcpy(base + MALI_RP_OFF_HEAP, &heap, sizeof(heap));

    ValhallTilerContext tctx;
    valhall_emit_tiler_context(&tctx,
                               _rpBo.gpu_iova + MALI_RP_OFF_POLY_LIST,
                               _rpBo.gpu_iova + MALI_RP_OFF_HEAP,
                               (uint32_t)[_colorTarget width],
                               (uint32_t)[_colorTarget height]);
    memcpy(base + MALI_RP_OFF_TCTX, &tctx, sizeof(tctx));

    ValhallLocalStorage tls;
    memset(&tls, 0, sizeof(tls));
    tls.wls_cfg = 0x1Fu;
    memcpy(base + MALI_RP_OFF_TLS, &tls, sizeof(tls));

    ValhallDepthStencilDesc zsd;
    valhall_emit_depth_stencil_disabled(&zsd);
    memcpy(base + MALI_RP_OFF_ZSD, &zsd, sizeof(zsd));

    /* Default 6-vertex fullscreen quad (pos float4 + uv float2 + pad2 = 32 B/vertex) */
    static const float kQuadVerts[6][8] = {
        { -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f, 0.0f },
        {  1.0f, -1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 0.0f },
        { -1.0f,  1.0f, 0.0f, 1.0f,  0.0f, 0.0f, 0.0f, 0.0f },
        {  1.0f, -1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 0.0f },
        {  1.0f,  1.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 0.0f },
        { -1.0f,  1.0f, 0.0f, 1.0f,  0.0f, 0.0f, 0.0f, 0.0f },
    };
    memcpy(base + MALI_RP_OFF_DEFAULT_VBO, kQuadVerts, sizeof(kQuadVerts));

    _drawArenaOff = MALI_RP_OFF_DRAW_ARENA;
    _firstDrawOff = 0u;
    _lastDrawOff = 0u;
    _drawCount = 0u;
    _hasRpBo = YES;
    return YES;
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount {
    [self drawPrimitives:primitiveType vertexStart:vertexStart
             vertexCount:vertexCount instanceCount:1u];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount
         instanceCount:(NSUInteger)instanceCount {
    if (_ended || !_colorTarget || vertexCount == 0u) {
        return;
    }
    NativeMaliFunction *vs = _pipeline ? [_pipeline vertexFunction] : nil;
    NativeMaliFunction *fs = _pipeline ? [_pipeline fragmentFunction] : nil;
    if (!vs || ![vs hasCompiledBinary] || !fs || ![fs hasCompiledBinary]) {
        return;
    }
    if (![self ensureRenderPassBo] ||
        _drawArenaOff + MALI_RP_DRAW_STRIDE > MALI_RP_OFF_POLY_LIST) {
        return;
    }

    uint32_t drawMode = VALHALL_DRAW_TRIANGLES;
    switch (primitiveType) {
        case MTLPrimitiveTypePoint:         drawMode = VALHALL_DRAW_POINTS; break;
        case MTLPrimitiveTypeLine:          drawMode = VALHALL_DRAW_LINES; break;
        case MTLPrimitiveTypeLineStrip:     drawMode = VALHALL_DRAW_LINE_STRIP; break;
        case MTLPrimitiveTypeTriangleStrip: drawMode = VALHALL_DRAW_TRIANGLE_STRIP; break;
        default:                            drawMode = VALHALL_DRAW_TRIANGLES; break;
    }

    const uint32_t off = _drawArenaOff;
    _drawArenaOff += MALI_RP_DRAW_STRIDE;
    uint8_t *base = (uint8_t *)(uintptr_t)_rpBo.cpu_addr;
    uint8_t *blk = base + off;
    const uint64_t blkIova = _rpBo.gpu_iova + off;
    memset(blk, 0, MALI_RP_DRAW_STRIDE);

    const ValhallCompiledShader *vci = [vs compiledInfo];
    const ValhallCompiledShader *fci = [fs compiledInfo];
    const BOOL hasVar = ([vs hasSecondaryBinary] && vci->varying_stride > 0u);

    /* +0x180: VS Position Shader Program */
    ValhallShaderProgram vposProg;
    valhall_emit_shader_program(&vposProg, VALHALL_STAGE_VERTEX, [vs shaderBinaryIova],
                                vci->preload_mask, vci->reg_32_per_thread);
    memcpy(blk + 0x180u, &vposProg, sizeof(vposProg));

    /* +0x1A0: VS Varying Shader Program (if IDVS secondary shader present) */
    if (hasVar) {
        ValhallShaderProgram vvarProg;
        valhall_emit_shader_program(&vvarProg, VALHALL_STAGE_VERTEX, [vs secondaryBinaryIova],
                                    vci->secondary_preload_mask, vci->reg_32_per_thread);
        memcpy(blk + 0x1A0u, &vvarProg, sizeof(vvarProg));
    }

    /* +0x1C0: FS Shader Program */
    ValhallShaderProgram fprog;
    valhall_emit_shader_program(&fprog, VALHALL_STAGE_FRAGMENT, [fs shaderBinaryIova],
                                fci->preload_mask, fci->reg_32_per_thread);
    memcpy(blk + 0x1C0u, &fprog, sizeof(fprog));

    /* +0x1E0: Fixed-Function Blend Descriptor */
    const MTLPixelFormat targetFmt = [_colorTarget pixelFormat];
    const uint32_t convFmt = mapMetalFormatToValhallConv(targetFmt);
    const bool targetSrgb = (targetFmt == MTLPixelFormatBGRA8Unorm_sRGB ||
                             targetFmt == MTLPixelFormatRGBA8Unorm_sRGB);
    const bool enableBlend = (_pipeline && [_pipeline isBlendingEnabled]);
    ValhallBlendDesc blend;
    valhall_emit_blend_desc(&blend, 0u, convFmt, targetSrgb, enableBlend, true);
    memcpy(blk + 0x1E0u, &blend, sizeof(blend));

    /* +0x200..+0x29F: Fragment Texture + Sampler Resource Table (when FS samples textures) */
    uint64_t fsResIova = 0u;
    if (fci->uses_textures && _ftexs[0]) {
        uint32_t pixFmt = VALHALL_PIXFMT_BGRA8_UNORM;
        uint32_t texSwiz = VALHALL_SWIZZLE_RGBA;
        uint32_t clumpFmt = VALHALL_CLUMP_FMT_RAW32;
        (void)mapMetalFormatToValhallTexture([_ftexs[0] pixelFormat],
                                             &pixFmt, &texSwiz, &clumpFmt);

        const uint32_t texW = (uint32_t)[_ftexs[0] width];
        const uint32_t texH = (uint32_t)[_ftexs[0] height];
        const uint32_t texBpr = (uint32_t)[_ftexs[0] bytesPerRow];
        const uint32_t texSz = texBpr * texH;

        ValhallGenericPlaneDesc plane;
        valhall_emit_generic_plane(&plane, [_ftexs[0] gpuAddress], texBpr, texSz, clumpFmt);
        memcpy(blk + 0x280u, &plane, sizeof(plane));

        ValhallTextureDesc tdesc;
        valhall_emit_texture_2d(&tdesc, texW, texH, pixFmt, texSwiz, blkIova + 0x280u);
        memcpy(blk + 0x240u, &tdesc, sizeof(tdesc));

        const bool nearest = _fsamps[0] ? ([_fsamps[0] nearestFilter] ? true : false) : false;
        const bool clamp = _fsamps[0] ? ([_fsamps[0] clampToEdge] ? true : false) : true;
        ValhallSamplerDesc sdesc;
        valhall_emit_sampler_2d(&sdesc, nearest, clamp);
        memcpy(blk + 0x260u, &sdesc, sizeof(sdesc));

        /* 4-entry aligned Resource Table (v9.xml:1523): entry 0 = [Texture, Sampler] (64 B) */
        ValhallResourceDesc rtab[VALHALL_RES_TABLE_ALIGN_ENTRIES];
        memset(rtab, 0, sizeof(rtab));
        valhall_emit_resource_desc(&rtab[0], blkIova + 0x240u, 64u, true);
        memcpy(blk + 0x200u, rtab, sizeof(rtab));
        fsResIova = blkIova + 0x200u;
    }

    /* +0x2A0: VS FAU uniforms (u0 = VBO GPU IOVA) */
    uint64_t vsFau[2] = { 0u, 0u };
    const uint32_t vStride = (vci->shader_role == VALHALL_SHADER_ROLE_TEX2D_QUAD_VS) ? 32u : 16u;
    if (_vbufs[0]) {
        vsFau[0] = [_vbufs[0] gpuAddress] + _voffs[0] + (uint64_t)vertexStart * vStride;
    } else {
        vsFau[0] = _rpBo.gpu_iova + MALI_RP_OFF_DEFAULT_VBO;
    }
    memcpy(blk + 0x2A0u, vsFau, sizeof(vsFau));

    /* +0x2C0: FS FAU uniforms */
    uint64_t fsFau[4] = { 0u, 0u, 0u, 0u };
    float rgba[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    if (_fbufs[0] && [_fbufs[0] contents] && [_fbufs[0] length] >= _foffs[0] + 16u) {
        memcpy(rgba, (const uint8_t *)[_fbufs[0] contents] + _foffs[0], 16u);
    }
    const uint64_t rgPair = (uint64_t)valhall_f32_to_u32(rgba[0]) |
                            ((uint64_t)valhall_f32_to_u32(rgba[1]) << 32);
    const uint64_t baPair = (uint64_t)valhall_f32_to_u32(rgba[2]) |
                            ((uint64_t)valhall_f32_to_u32(rgba[3]) << 32);
    if (fci->uses_textures) {
        fsFau[0] = (uint64_t)VALHALL_TEX2D_DEFAULT_HANDLE;
        fsFau[1] = rgPair;
        fsFau[2] = baPair;
    } else if (fci->uses_tile_store) {
        fsFau[0] = (uint64_t)VALHALL_TILE_PIXEL_CURRENT_RT0 | ((uint64_t)convFmt << 32);
        fsFau[1] = rgPair;
        fsFau[2] = baPair;
    } else {
        fsFau[0] = rgPair;
        fsFau[1] = baPair;
    }
    memcpy(blk + 0x2C0u, fsFau, sizeof(fsFau));

    /* +0x000: ValhallMallocVertexJob (384 B, align 128 -> JS1) */
    ValhallDrawDesc dcd;
    valhall_emit_draw_desc(&dcd, blkIova + 0x1C0u, fsResIova,
                           _rpBo.gpu_iova + MALI_RP_OFF_TLS,
                           blkIova + 0x1E0u, 1u, 0x1u);
    dcd.depth_stencil = _rpBo.gpu_iova + MALI_RP_OFF_ZSD;
    dcd.shader.fau = blkIova + 0x2C0u;
    dcd.shader.fau_count = fci->fau_count;

    ValhallShaderEnv posEnv;
    memset(&posEnv, 0, sizeof(posEnv));
    posEnv.shader = blkIova + 0x180u;
    posEnv.thread_storage = _rpBo.gpu_iova + MALI_RP_OFF_TLS;
    posEnv.fau = blkIova + 0x2A0u;
    posEnv.fau_count = vci->fau_count;

    ValhallShaderEnv varEnv;
    memset(&varEnv, 0, sizeof(varEnv));
    if (hasVar) {
        varEnv.shader = blkIova + 0x1A0u;
        varEnv.thread_storage = _rpBo.gpu_iova + MALI_RP_OFF_TLS;
        varEnv.fau = blkIova + 0x2A0u;
        varEnv.fau_count = vci->fau_count;
    }

    const uint32_t fbW = (uint32_t)[_colorTarget width];
    const uint32_t fbH = (uint32_t)[_colorTarget height];
    const uint32_t scMinX = (uint32_t)_scissor.x;
    const uint32_t scMinY = (uint32_t)_scissor.y;
    const uint32_t scMaxX = (_scissor.width > 0u) ? (uint32_t)(_scissor.x + _scissor.width - 1u)
                                                  : (fbW > 0u ? fbW - 1u : 0u);
    const uint32_t scMaxY = (_scissor.height > 0u) ? (uint32_t)(_scissor.y + _scissor.height - 1u)
                                                   : (fbH > 0u ? fbH - 1u : 0u);

    const uint16_t jobIdx = (uint16_t)(_drawCount + 1u);
    const uint16_t dep1 = _drawCount;
    ValhallMallocVertexJob mvj;
    valhall_emit_malloc_vertex_job(&mvj, jobIdx, dep1, 0u, drawMode,
                                   (uint32_t)vertexCount, (uint32_t)instanceCount,
                                   hasVar ? vci->varying_stride : 0u,
                                   scMinX, scMinY, scMaxX, scMaxY,
                                   _rpBo.gpu_iova + MALI_RP_OFF_TCTX,
                                   &dcd, &posEnv, hasVar ? &varEnv : NULL);
    memcpy(blk, &mvj, sizeof(mvj));

    if (_drawCount == 0u) {
        _firstDrawOff = off;
    } else {
        /* Chain previous MALLOC_VERTEX_JOB.hdr.next -> this job */
        ValhallJobHeader prevHdr;
        memcpy(&prevHdr, base + _lastDrawOff, sizeof(prevHdr));
        prevHdr.next = blkIova;
        memcpy(base + _lastDrawOff, &prevHdr, sizeof(prevHdr));
    }
    _lastDrawOff = off;
    ++_drawCount;
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(NativeMaliBuffer *)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset {
    (void)indexType; (void)indexBuffer; (void)indexBufferOffset;
    [self drawPrimitives:primitiveType vertexStart:0u vertexCount:indexCount instanceCount:1u];
}

- (void)endEncoding {
    if (_ended) {
        return;
    }
    _ended = YES;

    if (!_colorTarget) {
        return;
    }
    uint32_t intFmt = 0u, wbFmt = 0u, swiz = 0u;
    bool isSrgb = false;
    if (!mapMetalFormatToValhallRT([_colorTarget pixelFormat],
                                   &intFmt, &wbFmt, &swiz, &isSrgb)) {
        return;
    }

    /* Path A: Render pass has >=1 Valhall v9 MALLOC_VERTEX_JOB draws!
     * Finalize MFBD + RT0 + FRAGMENT_JOB in the shared _rpBo pointing at the exact same
     * ValhallTilerContext, then submit JS1 (MALLOC_VERTEX chain) followed by JS0 (FRAGMENT)! */
    if (_hasRpBo && _drawCount > 0u) {
        uint8_t *base = (uint8_t *)(uintptr_t)_rpBo.cpu_addr;
        const uint32_t w = (uint32_t)[_colorTarget width];
        const uint32_t h = (uint32_t)[_colorTarget height];
        const uint32_t bpr = (uint32_t)[_colorTarget bytesPerRow];
        const bool cleanWrite = (_colorLoadAction == MTLLoadActionClear);
        const uint32_t clearWord = valhall_pack_rgba8_clear(
            _clearColor.red, _clearColor.green, _clearColor.blue, _clearColor.alpha);

        ValhallFramebufferDesc mfbd;
        valhall_emit_mfbd(&mfbd, w, h, 1u, 1024u, _rpBo.gpu_iova + MALI_RP_OFF_TCTX, false);
        memcpy(base + MALI_RP_OFF_MFBD, &mfbd, sizeof(mfbd));

        ValhallRgbRenderTarget rt0;
        valhall_emit_rgb_render_target(&rt0, [_colorTarget gpuAddress], bpr,
                                       intFmt, wbFmt, swiz, isSrgb,
                                       (_colorStoreAction == MTLStoreActionStore),
                                       cleanWrite, clearWord);
        memcpy(base + MALI_RP_OFF_RT0, &rt0, sizeof(rt0));

        ValhallFragmentJob fjob;
        valhall_emit_fragment_job(&fjob, 1u, 0u, 0u, w, h,
                                  _rpBo.gpu_iova + MALI_RP_OFF_MFBD, 1u, false);
        memcpy(base + MALI_RP_OFF_FRAG_JOB, &fjob, sizeof(fjob));

        MaliRecordedJob js1Rec;
        memset(&js1Rec, 0, sizeof(js1Rec));
        js1Rec.js_slot = 1u;
        js1Rec.flags = MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2;
        js1Rec.head_iova = _rpBo.gpu_iova + _firstDrawOff;
        js1Rec.target_bo_handle = _rpBo.handle;
        js1Rec.cmd_bo = _rpBo;
        js1Rec.owns_cmd_bo = YES;

        MaliRecordedJob js0Rec;
        memset(&js0Rec, 0, sizeof(js0Rec));
        js0Rec.js_slot = 0u;
        js0Rec.flags = MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2;
        js0Rec.head_iova = _rpBo.gpu_iova + MALI_RP_OFF_FRAG_JOB;
        js0Rec.target_bo_handle = _rpBo.handle;
        js0Rec.owns_cmd_bo = NO; /* Owned by js1Rec */

        if ([_cmdBuf appendRecordedJob:&js1Rec]) {
            _hasRpBo = NO; /* Ownership transferred to _cmdBuf */
            (void)[_cmdBuf appendRecordedJob:&js0Rec];
            [_cmdBuf noteOutputBoHandle:[_colorTarget boHandle]];
            _emittedClear = YES;
        }
        return;
    }

    /* Path B: Zero-Shader Hardware 2D Clear on JS0 (MTLLoadActionClear with 0 draws). */
    if (!_emittedClear &&
        _colorLoadAction == MTLLoadActionClear &&
        _colorStoreAction == MTLStoreActionStore) {
        NativeMaliDevice *dev = [_cmdBuf device];
        MaliMappedBo cmdBo;
        memset(&cmdBo, 0, sizeof(cmdBo));
        [dev lockKernel];
        const int rc = mali_kc_alloc_bo([dev kernelClient],
                                        VALHALL_CLEAR_CMD_BO_MIN_BYTES,
                                        128u, 0u, true, &cmdBo);
        [dev unlockKernel];
        if (rc == 0 && cmdBo.is_mapped && cmdBo.cpu_addr != 0u) {
            ValhallClear2DParams cp;
            memset(&cp, 0, sizeof(cp));
            cp.target_iova = [_colorTarget gpuAddress];
            cp.width = (uint32_t)[_colorTarget width];
            cp.height = (uint32_t)[_colorTarget height];
            cp.row_stride = (uint32_t)[_colorTarget bytesPerRow];
            cp.internal_fmt = intFmt;
            cp.wb_fmt = wbFmt;
            cp.swizzle = swiz;
            cp.is_srgb = isSrgb;
            cp.clear_rgba_word = valhall_pack_rgba8_clear(
                _clearColor.red, _clearColor.green, _clearColor.blue, _clearColor.alpha);

            const uint64_t headIova = valhall_build_2d_clear_chain(
                (uint8_t *)(uintptr_t)cmdBo.cpu_addr,
                cmdBo.gpu_iova, cmdBo.size_bytes, &cp);
            if (headIova != 0u) {
                MaliRecordedJob rec;
                memset(&rec, 0, sizeof(rec));
                rec.js_slot = 0u;  /* JS0: Fragment slot */
                rec.flags = MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2;
                rec.head_iova = headIova;
                rec.target_bo_handle = cmdBo.handle;
                rec.cmd_bo = cmdBo;
                rec.owns_cmd_bo = YES;
                if ([_cmdBuf appendRecordedJob:&rec]) {
                    [_cmdBuf noteOutputBoHandle:[_colorTarget boHandle]];
                    _emittedClear = YES;
                } else {
                    [dev lockKernel];
                    (void)mali_kc_free_bo([dev kernelClient], &cmdBo);
                    [dev unlockKernel];
                }
            } else {
                [dev lockKernel];
                (void)mali_kc_free_bo([dev kernelClient], &cmdBo);
                [dev unlockKernel];
            }
        }
    }
}

@end

@implementation NativeMaliCommandBuffer

- (id)initWithQueue:(NativeMaliCommandQueue *)queue device:(NativeMaliDevice *)dev {
    self = [super init];
    if (self) {
        _queue = [queue retain];
        _device = [dev retain];
        _status = MTLCommandBufferStatusNotEnqueued;
    }
    return self;
}

- (void)dealloc {
    if (_device) {
        [_device lockKernel];
        for (uint32_t i = 0u; i < _jobCount; ++i) {
            if (_jobs[i].owns_cmd_bo && _jobs[i].cmd_bo.handle != 0u) {
                (void)mali_kc_free_bo([_device kernelClient], &_jobs[i].cmd_bo);
            }
        }
        [_device unlockKernel];
    }
    for (uint32_t i = 0u; i < _scheduledCount; ++i) {
        if (_scheduledHandlers[i]) {
            _Block_release(_scheduledHandlers[i]);
        }
    }
    for (uint32_t i = 0u; i < _completedCount; ++i) {
        if (_completedHandlers[i]) {
            _Block_release(_completedHandlers[i]);
        }
    }
    [_error release];
    [_label release];
    [_queue release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLCommandBuffer") == 0) ? YES : [super conformsToProtocol:p];
}

- (BOOL)appendRecordedJob:(const MaliRecordedJob *)job {
    if (!job || _jobCount >= MALI_CMDBUF_MAX_JOBS) {
        return NO;
    }
    _jobs[_jobCount++] = *job;
    return YES;
}

- (void)noteOutputBoHandle:(uint64_t)boHandle {
    if (boHandle == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < _syncOutCount; ++i) {
        if (_syncOutBos[i] == boHandle) {
            return;
        }
    }
    if (_syncOutCount < MALI_CMDBUF_MAX_SYNC_BOS) {
        _syncOutBos[_syncOutCount++] = boHandle;
    }
}

- (void)failWithCode:(NSInteger)code message:(const char *)msg {
    if (!_error) {
        _error = [makeMaliError(code, msg) retain];
    }
}

- (NativeMaliDevice *)device { return _device; }
- (NativeMaliCommandQueue *)commandQueue { return _queue; }
- (MTLCommandBufferStatus)status { return _status; }
- (NSError *)error { return _error; }
- (double)GPUStartTime { return _gpuStartTime; }
- (double)GPUEndTime { return _gpuEndTime; }

- (void)enqueue {
    if (_status == MTLCommandBufferStatusNotEnqueued) {
        _status = MTLCommandBufferStatusEnqueued;
    }
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    if (block && _scheduledCount < MALI_CMDBUF_MAX_HANDLERS) {
        _scheduledHandlers[_scheduledCount++] = (MTLCommandBufferHandler)_Block_copy(block);
    }
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)block {
    if (block && _completedCount < MALI_CMDBUF_MAX_HANDLERS) {
        _completedHandlers[_completedCount++] = (MTLCommandBufferHandler)_Block_copy(block);
    }
}

- (void)commit {
    if (_status >= MTLCommandBufferStatusCommitted) {
        return;
    }
    _status = MTLCommandBufferStatusCommitted;
    _gpuStartTime = (double)mach_absolute_time() * 1e-9;

    BOOL failed = (_error != nil);
    [_device lockKernel];
    MaliKernelClient *kc = [_device kernelClient];
    if (!failed && kc && kc->connected) {
        for (uint32_t i = 0u; i < _jobCount; ++i) {
            MtkMaliSubmitJobReply rep;
            memset(&rep, 0, sizeof(rep));
            const int rc = mali_kc_submit_job(kc, _jobs[i].js_slot, _jobs[i].head_iova,
                                              _jobs[i].target_bo_handle, _jobs[i].flags,
                                              500000u, &rep);
            _lastFence = rep.fence;
            _lastCycles = rep.gpu_cycles;
            if (rc != 0) {
                failed = YES;
                [self failWithCode:rc message:"NativeMtkMali SubmitJob failed or timed out"];
                break;
            }
        }
        /* Synchronize GPU-written BOs / IOSurfaces back to CPU visibility. */
        if (!failed) {
            for (uint32_t i = 0u; i < _syncOutCount; ++i) {
                (void)mali_kc_sync(kc, MTK_MALI_SYNC_BO_TO_CPU,
                                   0u, _syncOutBos[i], 0u, 0u, NULL);
            }
        }
    }
    [_device unlockKernel];

    _gpuEndTime = (double)mach_absolute_time() * 1e-9;
    _status = MTLCommandBufferStatusScheduled;
    for (uint32_t i = 0u; i < _scheduledCount; ++i) {
        if (_scheduledHandlers[i]) {
            _scheduledHandlers[i](self);
        }
    }
    _status = failed ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    for (uint32_t i = 0u; i < _completedCount; ++i) {
        if (_completedHandlers[i]) {
            _completedHandlers[i](self);
        }
    }
}

- (void)waitUntilScheduled {
    if (_status < MTLCommandBufferStatusScheduled) {
        [self commit];
    }
}

- (void)waitUntilCompleted {
    if (_status < MTLCommandBufferStatusCompleted) {
        [self commit];
    }
    if (_lastFence != 0u && _device) {
        [_device lockKernel];
        (void)mali_kc_sync([_device kernelClient], MTK_MALI_SYNC_WAIT_FENCE,
                           _lastFence, 0u, 0u, 0u, NULL);
        [_device unlockKernel];
    }
}

- (id)blitCommandEncoder {
    return [[[NativeMaliBlitCommandEncoder alloc] initWithCommandBuffer:self] autorelease];
}

- (id)computeCommandEncoder {
    return [[[NativeMaliComputeCommandEncoder alloc] initWithCommandBuffer:self] autorelease];
}

- (id)computeCommandEncoderWithDispatchType:(NSUInteger)dispatchType {
    (void)dispatchType;
    return [self computeCommandEncoder];
}

- (id)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)renderPassDescriptor {
    return [[[NativeMaliRenderCommandEncoder alloc]
                initWithCommandBuffer:self descriptor:renderPassDescriptor] autorelease];
}

@end

@implementation NativeMaliCommandQueue

- (id)initWithDevice:(NativeMaliDevice *)dev {
    self = [super init];
    if (self) {
        _device = [dev retain];
    }
    return self;
}

- (void)dealloc {
    [_label release];
    [_device release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLCommandQueue") == 0) ? YES : [super conformsToProtocol:p];
}
- (id)device { return _device; }
- (id)commandBuffer {
    return [[[NativeMaliCommandBuffer alloc] initWithQueue:self device:_device] autorelease];
}
- (id)commandBufferWithUnretainedReferences { return [self commandBuffer]; }
- (id)commandBufferWithDescriptor:(id)desc { (void)desc; return [self commandBuffer]; }
@end

@implementation NativeMaliDevice

- (id)initWithAcceleratorPort:(uint32_t)port {
    self = [super init];
    if (!self) {
        return nil;
    }
    if (port == 0u || bootArgEquals("mtk-mali-metal=0")) {
        [self release];
        return nil;
    }
    if (!IOObjectConformsTo((io_object_t)port, "NativeMtkMaliAccelerator")) {
        [self release];
        return nil;
    }

    disableQuartzCoreCompression();
    ensureDefaultValhallCompiler();

    (void)IOObjectRetain((io_object_t)port);
    _ioCtx.service = (io_service_t)port;
    (void)IORegistryEntryGetRegistryEntryID((io_object_t)port, &_registryID);
    _ioCtx.registry_id = _registryID;

    if (IOServiceOpen(_ioCtx.service, mach_task_self(), MTK_MALI_OPEN_TYPE, &_ioCtx.connect) != 0 ||
        _ioCtx.connect == 0u) {
        (void)IOObjectRelease(_ioCtx.service);
        _ioCtx.service = 0u;
        [self release];
        return nil;
    }

    MaliKernelTransport transport;
    memset(&transport, 0, sizeof(transport));
    transport.ctx = &_ioCtx;
    transport.call_struct = &iokitCallStruct;
    transport.map_memory = &iokitMapMemory;
    transport.unmap_memory = &iokitUnmapMemory;
    transport.close_conn = &iokitCloseConn;

    if (mali_kc_init(&_kc, &transport) != 0) {
        iokitCloseConn(&_ioCtx);
        [self release];
        return nil;
    }

    pthread_mutex_init(&_lock, NULL);
    _lockInit = YES;

    char nameBuf[128];
    snprintf(nameBuf, sizeof(nameBuf),
             "ARM Mali-G57 MC2 (id=0x%04x r%up%u, AS%u, %u MHz)",
             (unsigned)_kc.info.product_id, (unsigned)_kc.info.major,
             (unsigned)_kc.info.minor, (unsigned)_kc.info.assigned_as,
             (unsigned)_kc.info.max_opp_mhz);
    _deviceName = [[NSString stringWithUTF8String:nameBuf] retain];

    /* Optional on-open Valhall v9 WRITE_VALUE userspace probe (mtk-mali-metal-probe=1). */
    if (bootArgEquals("mtk-mali-metal-probe=1")) {
        MaliMappedBo probeBo;
        if (mali_kc_alloc_bo(&_kc, 4096u, 128u, 0u, true, &probeBo) == 0 &&
            probeBo.is_mapped && probeBo.cpu_addr != 0u) {
            uint8_t *p = (uint8_t *)(uintptr_t)probeBo.cpu_addr;
            memset(p, 0, 4096u);
            ValhallWriteValueJob j1;
            valhall_emit_write_value_job(&j1, 1u, 0u, 0u, probeBo.gpu_iova + 0x200u,
                                         VALHALL_WV_IMM_64, UINT64_C(0x4D4554414C4D414C));
            memcpy(p, &j1, sizeof(j1));
            MtkMaliSubmitJobReply srep;
            (void)mali_kc_submit_job(&_kc, 1u, probeBo.gpu_iova, probeBo.handle,
                                     MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_INVAL_BO,
                                     100000u, &srep);
            (void)mali_kc_free_bo(&_kc, &probeBo);
        }
    }

    return self;
}

- (void)dealloc {
    mali_kc_close(&_kc);
    if (_lockInit) {
        pthread_mutex_destroy(&_lock);
        _lockInit = NO;
    }
    [_deviceName release];
    [super dealloc];
}

- (BOOL)conformsToProtocol:(Protocol *)p {
    const char *n = p ? protocol_getName(p) : NULL;
    return (n && strcmp(n, "MTLDevice") == 0) ? YES : [super conformsToProtocol:p];
}

- (MaliKernelClient *)kernelClient { return &_kc; }
- (void)lockKernel { if (_lockInit) pthread_mutex_lock(&_lock); }
- (void)unlockKernel { if (_lockInit) pthread_mutex_unlock(&_lock); }

/* --- MTLDevice identity & capability queries --- */
- (NSString *)name { return _deviceName; }
- (uint64_t)registryID { return _registryID; }
- (BOOL)hasUnifiedMemory { return YES; }
- (BOOL)isLowPower { return NO; }
- (BOOL)isHeadless { return NO; }
- (BOOL)isRemovable { return NO; }
- (uint64_t)recommendedMaxWorkingSetSize { return UINT64_C(512) * 1024u * 1024u; }
- (NSUInteger)maxBufferLength { return (NSUInteger)_kc.info.max_bo_bytes; }
- (NSUInteger)maxThreadgroupMemoryLength { return 32768u; }
- (MTLSize)maxThreadsPerThreadgroup {
    MTLSize s = { VALHALL_MAX_WG_SIZE, VALHALL_MAX_WG_SIZE, VALHALL_MAX_WG_SIZE };
    return s;
}
- (NSUInteger)minimumLinearTextureAlignmentForPixelFormat:(MTLPixelFormat)fmt {
    (void)fmt;
    return 64u;
}
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)fmt {
    (void)fmt;
    return 64u;
}
- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily {
    return (gpuFamily == MTLGPUFamilyCommon1 || gpuFamily == MTLGPUFamilyCommon2 ||
            gpuFamily == MTLGPUFamilyApple1 || gpuFamily == MTLGPUFamilyApple2 ||
            gpuFamily == MTLGPUFamilyApple3 || gpuFamily == MTLGPUFamilyApple4);
}
- (BOOL)supportsFeatureSet:(NSUInteger)featureSet {
    return featureSet <= 12u;
}
- (BOOL)supportsTextureSampleCount:(NSUInteger)sampleCount {
    return sampleCount == 1u || sampleCount == 4u;
}

/* --- MTLDevice factories --- */
- (id)newCommandQueue {
    return [[NativeMaliCommandQueue alloc] initWithDevice:self];
}
- (id)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)maxCount {
    (void)maxCount;
    return [self newCommandQueue];
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return [[NativeMaliBuffer alloc] initWithDevice:self length:length
                                            options:options initialBytes:NULL];
}
- (id)newBufferWithBytes:(const void *)pointer
                  length:(NSUInteger)length
                 options:(MTLResourceOptions)options {
    return [[NativeMaliBuffer alloc] initWithDevice:self length:length
                                            options:options initialBytes:pointer];
}
- (id)newBufferWithBytesNoCopy:(void *)pointer
                        length:(NSUInteger)length
                       options:(MTLResourceOptions)options
                   deallocator:(void (^)(void *, NSUInteger))deallocator {
    (void)deallocator;
    return [[NativeMaliBuffer alloc] initWithDevice:self length:length
                                            options:options initialBytes:pointer];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return [[NativeMaliTexture alloc] initWithDevice:self descriptor:descriptor];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                     iosurface:(IOSurfaceRef)iosurface
                         plane:(NSUInteger)plane {
    return [[NativeMaliTexture alloc] initWithDevice:self descriptor:descriptor
                                           iosurface:iosurface plane:plane];
}
- (id)newDefaultLibrary {
    return [[NativeMaliLibrary alloc] initWithDevice:self data:NULL length:0u isSource:NO];
}
- (id)newLibraryWithData:(NSData *)data error:(NSError **)error {
    if (!data) {
        if (error) *error = makeMaliError(-1001, "Nil AIR library data");
        return nil;
    }
    return [[NativeMaliLibrary alloc] initWithDevice:self
                                                data:[data bytes]
                                              length:(size_t)[data length]
                                            isSource:NO];
}
- (id)newLibraryWithSource:(NSString *)source options:(id)options error:(NSError **)error {
    (void)options;
    const char *s = source ? [source UTF8String] : NULL;
    if (!s) {
        if (error) *error = makeMaliError(-1002, "Nil MSL shader source");
        return nil;
    }
    return [[NativeMaliLibrary alloc] initWithDevice:self
                                                data:s length:strlen(s) isSource:YES];
}
- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                     error:(NSError **)error {
    if (!descriptor) {
        if (error) *error = makeMaliError(-1003, "Nil render pipeline descriptor");
        return nil;
    }
    return [[NativeMaliRenderPipelineState alloc] initWithDevice:self descriptor:descriptor];
}
- (id)newComputePipelineStateWithFunction:(NativeMaliFunction *)computeFunction
                                    error:(NSError **)error {
    if (!computeFunction) {
        if (error) *error = makeMaliError(-1004, "Nil compute function");
        return nil;
    }
    return [[NativeMaliComputePipelineState alloc] initWithDevice:self
                                                         function:computeFunction
                                                            label:nil];
}
- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor
                                    options:(NSUInteger)options
                                 reflection:(id *)reflection
                                      error:(NSError **)error {
    (void)options;
    if (reflection) *reflection = nil;
    if (!descriptor || ![descriptor computeFunction]) {
        if (error) *error = makeMaliError(-1005, "Invalid compute pipeline descriptor");
        return nil;
    }
    return [[NativeMaliComputePipelineState alloc] initWithDevice:self
                                                         function:[descriptor computeFunction]
                                                            label:[descriptor label]];
}
- (id)newDepthStencilStateWithDescriptor:(id)descriptor {
    (void)descriptor;
    return [[NativeMaliDepthStencilState alloc] initWithDevice:self];
}
- (id)newSamplerStateWithDescriptor:(id)descriptor {
    return [[NativeMaliSamplerState alloc] initWithDevice:self descriptor:descriptor];
}
- (id)newFence { return [[NativeMaliFence alloc] initWithDevice:self]; }
- (id)newEvent { return [[NativeMaliEvent alloc] initWithDevice:self]; }
- (id)newSharedEvent { return [[NativeMaliEvent alloc] initWithDevice:self]; }

@end
