/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Self-contained arm64 iOS/iPadOS 17.7.11 (21H461) Objective-C, Foundation,
 * CoreFoundation, IOKit, IOSurface, and Metal ABI declarations for rootless
 * Linux cross-compilation of NativeMaliMetal.bundle (no Apple Xcode SDK needed).
 */
#ifndef CPDAY11_METAL_ABI_DECL_H
#define CPDAY11_METAL_ABI_DECL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * 1. Core Darwin / ObjC / POSIX Types & Externs
 * ============================================================================ */

typedef signed char BOOL;
#ifndef YES
#define YES ((BOOL)1)
#endif
#ifndef NO
#define NO ((BOOL)0)
#endif
#ifndef nil
#define nil ((id)0)
#endif

typedef long NSInteger;
typedef unsigned long NSUInteger;
typedef struct _NSRange {
    NSUInteger location;
    NSUInteger length;
} NSRange;

typedef uint32_t mach_port_t;
typedef int kern_return_t;
typedef uint32_t io_object_t;
typedef io_object_t io_service_t;
typedef io_object_t io_connect_t;
typedef uint64_t mach_vm_address_t;
typedef uint64_t mach_vm_size_t;

typedef const void *CFTypeRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFBoolean *CFBooleanRef;
typedef struct __IOSurface *IOSurfaceRef;

/* POSIX / libSystem externs */
extern void *malloc(size_t size);
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern int memcmp(const void *a, const void *b, size_t n);
extern int strcmp(const char *a, const char *b);
extern char *strstr(const char *haystack, const char *needle);
extern size_t strlen(const char *s);
extern int snprintf(char *buf, size_t size, const char *fmt, ...);
extern int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
extern mach_port_t mach_task_self(void);
extern uint64_t mach_absolute_time(void);

/* Simple pthread mutex ABI (opaque 64B struct on Darwin arm64) */
typedef struct {
    long __sig;
    char __opaque[56];
} darwin_pthread_mutex_t;

extern int pthread_mutex_init(darwin_pthread_mutex_t *mtx, const void *attr);
extern int pthread_mutex_destroy(darwin_pthread_mutex_t *mtx);
extern int pthread_mutex_lock(darwin_pthread_mutex_t *mtx);
extern int pthread_mutex_unlock(darwin_pthread_mutex_t *mtx);

/* ObjC runtime helpers */
#ifdef __OBJC__
@class Protocol;
#else
typedef struct objc_protocol Protocol;
#endif
extern const char *protocol_getName(Protocol *p);
extern Class objc_getClass(const char *name);
extern id objc_retain(id obj);
extern void objc_release(id obj);
extern id objc_autorelease(id obj);

/* CoreFoundation externs (for disabling IOSurface/FB compression in QuartzCore) */
extern const CFBooleanRef kCFBooleanFalse;
extern const CFStringRef kCFPreferencesCurrentApplication;
extern CFStringRef CFStringCreateWithCString(const void *alloc, const char *cStr, uint32_t encoding);
extern void CFRelease(CFTypeRef cf);
extern void CFPreferencesSetAppValue(CFStringRef key, CFTypeRef value, CFStringRef applicationID);
#define kCFStringEncodingUTF8 0x08000100u

/* IOKit externs */
extern int IOObjectConformsTo(io_object_t object, const char *className);
extern kern_return_t IORegistryEntryGetRegistryEntryID(io_object_t entry, uint64_t *entryID);
extern kern_return_t IOObjectRetain(io_object_t object);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOServiceOpen(io_service_t service, mach_port_t owningTask,
                                   uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectCallStructMethod(io_connect_t connection,
                                               uint32_t selector,
                                               const void *inputStruct,
                                               size_t inputStructCnt,
                                               void *outputStruct,
                                               size_t *outputStructCnt);
extern kern_return_t IOConnectMapMemory64(io_connect_t connect,
                                          uint32_t memoryType,
                                          mach_port_t intoTask,
                                          mach_vm_address_t *atAddress,
                                          mach_vm_size_t *ofSize,
                                          uint32_t options);
extern kern_return_t IOConnectUnmapMemory64(io_connect_t connect,
                                            uint32_t memoryType,
                                            mach_port_t fromTask,
                                            mach_vm_address_t atAddress);
#define kIOMapAnywhere 0x00000001u

/* IOSurface externs */
extern uint32_t IOSurfaceGetID(IOSurfaceRef buffer);
extern void *IOSurfaceGetBaseAddress(IOSurfaceRef buffer);
extern size_t IOSurfaceGetAllocSize(IOSurfaceRef buffer);
extern size_t IOSurfaceGetWidth(IOSurfaceRef buffer);
extern size_t IOSurfaceGetHeight(IOSurfaceRef buffer);
extern size_t IOSurfaceGetBytesPerRow(IOSurfaceRef buffer);
extern size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef buffer, size_t planeIndex);
extern void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef buffer, size_t planeIndex);
extern kern_return_t IOSurfaceLock(IOSurfaceRef buffer, uint32_t options, uint32_t *seed);
extern kern_return_t IOSurfaceUnlock(IOSurfaceRef buffer, uint32_t options, uint32_t *seed);
extern CFTypeRef CFRetain(CFTypeRef cf);

/* ============================================================================
 * 2. iPadOS 17.7.11 (21H461) Metal Enumerations & Value Structs
 * ============================================================================ */

typedef NSUInteger MTLPixelFormat;
enum {
    MTLPixelFormatInvalid            = 0,
    MTLPixelFormatR8Unorm            = 10,
    MTLPixelFormatRG8Unorm           = 30,
    MTLPixelFormatRGBA8Unorm         = 70,
    MTLPixelFormatRGBA8Unorm_sRGB    = 71,
    MTLPixelFormatBGRA8Unorm         = 80,
    MTLPixelFormatBGRA8Unorm_sRGB    = 81,
    MTLPixelFormatRGB10A2Unorm       = 90,
    MTLPixelFormatRGBA16Float        = 115,
    MTLPixelFormatRGBA32Float        = 125,
    MTLPixelFormatDepth32Float       = 252,
    MTLPixelFormatStencil8           = 253,
    MTLPixelFormatDepth32Float_Stencil8 = 260
};

typedef NSUInteger MTLTextureType;
enum {
    MTLTextureType1D        = 0,
    MTLTextureType2D        = 2,
    MTLTextureType2DArray   = 3,
    MTLTextureTypeCube      = 5,
    MTLTextureType3D        = 7
};

typedef NSUInteger MTLTextureUsage;
enum {
    MTLTextureUsageUnknown      = 0x0,
    MTLTextureUsageShaderRead   = 0x1,
    MTLTextureUsageShaderWrite  = 0x2,
    MTLTextureUsageRenderTarget = 0x4,
    MTLTextureUsagePixelFormatView = 0x10
};

typedef NSUInteger MTLStorageMode;
enum {
    MTLStorageModeShared     = 0,
    MTLStorageModeManaged    = 1,
    MTLStorageModePrivate    = 2,
    MTLStorageModeMemoryless = 3
};

typedef NSUInteger MTLCPUCacheMode;
enum {
    MTLCPUCacheModeDefaultCache  = 0,
    MTLCPUCacheModeWriteCombined = 1
};

typedef NSUInteger MTLResourceOptions;
enum {
    MTLResourceCPUCacheModeWriteCombined = 1u << 0,
    MTLResourceStorageModeShift          = 4u,
    MTLResourceStorageModeMask           = 0xFu << 4
};

typedef NSUInteger MTLLoadAction;
enum {
    MTLLoadActionDontCare = 0,
    MTLLoadActionLoad     = 1,
    MTLLoadActionClear    = 2
};

typedef NSUInteger MTLStoreAction;
enum {
    MTLStoreActionDontCare = 0,
    MTLStoreActionStore    = 1
};

typedef NSUInteger MTLPrimitiveType;
enum {
    MTLPrimitiveTypePoint         = 0,
    MTLPrimitiveTypeLine          = 1,
    MTLPrimitiveTypeLineStrip     = 2,
    MTLPrimitiveTypeTriangle      = 3,
    MTLPrimitiveTypeTriangleStrip = 4
};

typedef NSUInteger MTLIndexType;
enum {
    MTLIndexTypeUInt16 = 0,
    MTLIndexTypeUInt32 = 1
};

typedef NSUInteger MTLFunctionType;
enum {
    MTLFunctionTypeVertex       = 1,
    MTLFunctionTypeFragment     = 2,
    MTLFunctionTypeKernel       = 3,
    MTLFunctionTypeVisible      = 5,
    MTLFunctionTypeIntersection = 6,
    MTLFunctionTypeMesh         = 7,
    MTLFunctionTypeObject       = 8
};

typedef NSUInteger MTLCommandBufferStatus;
enum {
    MTLCommandBufferStatusNotEnqueued = 0,
    MTLCommandBufferStatusEnqueued    = 1,
    MTLCommandBufferStatusCommitted   = 2,
    MTLCommandBufferStatusScheduled   = 3,
    MTLCommandBufferStatusCompleted   = 4,
    MTLCommandBufferStatusError       = 5
};

typedef NSInteger MTLGPUFamily;
enum {
    MTLGPUFamilyApple1  = 1001,
    MTLGPUFamilyApple2  = 1002,
    MTLGPUFamilyApple3  = 1003,
    MTLGPUFamilyApple4  = 1004,
    MTLGPUFamilyCommon1 = 3001,
    MTLGPUFamilyCommon2 = 3002
};

typedef struct {
    double red;
    double green;
    double blue;
    double alpha;
} MTLClearColor;

typedef struct {
    NSUInteger x;
    NSUInteger y;
    NSUInteger z;
} MTLOrigin;

typedef struct {
    NSUInteger width;
    NSUInteger height;
    NSUInteger depth;
} MTLSize;

typedef struct {
    MTLOrigin origin;
    MTLSize   size;
} MTLRegion;

typedef struct {
    double originX;
    double originY;
    double width;
    double height;
    double znear;
    double zfar;
} MTLViewport;

typedef struct {
    NSUInteger x;
    NSUInteger y;
    NSUInteger width;
    NSUInteger height;
} MTLScissorRect;

/* ============================================================================
 * 3. Minimal Objective-C Base & Apple Metal.framework Forward Declarations
 * ============================================================================ */

#ifdef __OBJC__

@interface NSObject
+ (id)alloc;
- (id)init;
- (id)retain;
- (oneway void)release;
- (id)autorelease;
- (void)dealloc;
- (BOOL)conformsToProtocol:(Protocol *)aProtocol;
- (BOOL)respondsToSelector:(SEL)aSelector;
@end

@interface NSString : NSObject
+ (id)stringWithUTF8String:(const char *)cString;
- (const char *)UTF8String;
- (id)copy;
@end

@interface NSData : NSObject
- (const void *)bytes;
- (NSUInteger)length;
@end

@interface NSArray : NSObject
+ (id)arrayWithObjects:(const id *)objects count:(NSUInteger)cnt;
@end

@interface NSDictionary : NSObject
+ (id)dictionaryWithObject:(id)object forKey:(id)key;
@end

@interface NSError : NSObject
+ (id)errorWithDomain:(NSString *)domain code:(NSInteger)code userInfo:(NSDictionary *)dict;
@end

/* Apple Metal.framework exported base device class (21H461: 536 B, 575 methods).
 * _getMetalPluginClassForService requires [principalClass isSubclassOfClass:[_MTLDevice class]]. */
@interface _MTLDevice : NSObject
@end

/* Apple Metal.framework descriptor objects passed into our plugin by callers. */
@interface MTLTextureDescriptor : NSObject
- (MTLTextureType)textureType;
- (MTLPixelFormat)pixelFormat;
- (NSUInteger)width;
- (NSUInteger)height;
- (NSUInteger)depth;
- (NSUInteger)mipmapLevelCount;
- (NSUInteger)sampleCount;
- (NSUInteger)arrayLength;
- (MTLResourceOptions)resourceOptions;
- (MTLStorageMode)storageMode;
- (MTLCPUCacheMode)cpuCacheMode;
- (MTLTextureUsage)usage;
@end

@interface MTLRenderPassAttachmentDescriptor : NSObject
- (id)texture;
- (NSUInteger)level;
- (NSUInteger)slice;
- (MTLLoadAction)loadAction;
- (MTLStoreAction)storeAction;
@end

@interface MTLRenderPassColorAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
- (MTLClearColor)clearColor;
@end

@interface MTLRenderPassColorAttachmentDescriptorArray : NSObject
- (MTLRenderPassColorAttachmentDescriptor *)objectAtIndexedSubscript:(NSUInteger)attachmentIndex;
@end

@interface MTLRenderPassDepthAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
- (double)clearDepth;
@end

@interface MTLRenderPassDescriptor : NSObject
- (MTLRenderPassColorAttachmentDescriptorArray *)colorAttachments;
- (MTLRenderPassDepthAttachmentDescriptor *)depthAttachment;
@end

@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
- (MTLPixelFormat)pixelFormat;
- (BOOL)isBlendingEnabled;
@end

@interface MTLRenderPipelineColorAttachmentDescriptorArray : NSObject
- (MTLRenderPipelineColorAttachmentDescriptor *)objectAtIndexedSubscript:(NSUInteger)attachmentIndex;
@end

@interface MTLRenderPipelineDescriptor : NSObject
- (id)vertexFunction;
- (id)fragmentFunction;
- (NSString *)label;
- (MTLRenderPipelineColorAttachmentDescriptorArray *)colorAttachments;
@end

@interface MTLSamplerDescriptor : NSObject
- (NSUInteger)minFilter;
- (NSUInteger)magFilter;
- (NSUInteger)sAddressMode;
- (NSUInteger)tAddressMode;
@end

@interface MTLComputePipelineDescriptor : NSObject
- (id)computeFunction;
- (NSString *)label;
@end

typedef void (^MTLCommandBufferHandler)(id commandBuffer);

#endif /* __OBJC__ */

#endif  /* CPDAY11_METAL_ABI_DECL_H */
