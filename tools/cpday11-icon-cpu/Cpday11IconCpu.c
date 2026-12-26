/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Coolpad CPDAY11 (MT6789) CPU-GOP IconServices / CoreUI Compatibility Shim
 * for iPadOS 17.7.11 (21H461, arm64).
 *
 * Root cause on 21H461 without Metal/OpenGL acceleration:
 *   1. ISCompositor::init initializes _renderingMode = 1 (CoreImage/GPU).
 *   2. _CUIGraphicVariantVectorGlyph::_createGraphicVariantImageAtScale:...
 *      unconditionally builds CIImages and renders via
 *      +[CUIShapeEffectStack sharedCIContext]; with our CoreUI sharedCIContext
 *      nil fixup, [nil createCGImage:fromRect:] returns NULL and Settings
 *      sidebar / sub-item SF Symbol icons render blank.
 *
 * This opt-in userspace shim runs strictly inside iconservicesagent, validates
 * exact 21H461 framework LC_UUIDs, method type encodings, slid IMP addresses,
 * and ARM64 prologue instruction bytes, then:
 *   1. Forces -[ISCompositor renderingMode] to 0 (existing non-CI path).
 *   2. Composites the already-CoreGraphics-rasterized backgroundImage and
 *      symbolImage CGImageRefs on CPU via CGBitmapContext (zero GL/Metal/CI).
 *
 * Inspired by jerry-2009/UNIXNU_elden's 21H461 graphic-variant CPU workaround;
 * written standalone in pure C99 with zero Apple SDK header dependencies so it
 * cross-compiles reproducibly on Linux with clang + ld64.lld.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool cp_isfinite(double x) {
    return __builtin_isfinite(x) != 0;
}

static inline double cp_fabs(double x) {
    return __builtin_fabs(x);
}

/* -------------------------------------------------------------------------
 * Pure C99 placement math (host-testable on Linux without CoreGraphics).
 * ------------------------------------------------------------------------- */
typedef struct {
    double x;
    double y;
} CpPoint;

typedef struct {
    double width;
    double height;
} CpSize;

typedef struct {
    CpPoint origin;
    CpSize size;
} CpRect;

int cpday11_graphic_variant_calc_placement(size_t bg_w, size_t bg_h,
                                           size_t sym_w, size_t sym_h,
                                           CpRect destination,
                                           double source_scale,
                                           double output_scale,
                                           CpRect *out_placement)
{
    if (!out_placement) {
        return 1;
    }
    if (!bg_w || !bg_h || !sym_w || !sym_h ||
        bg_w > 4096u || bg_h > 4096u || sym_w > 16384u || sym_h > 16384u) {
        return 1;
    }
    if (!cp_isfinite(source_scale) || !cp_isfinite(output_scale) ||
        source_scale <= 0.0 || output_scale <= 0.0 ||
        source_scale > 64.0 || output_scale > 64.0) {
        return 1;
    }
    if (!cp_isfinite(destination.origin.x) || !cp_isfinite(destination.origin.y) ||
        !cp_isfinite(destination.size.width) || !cp_isfinite(destination.size.height) ||
        destination.size.width < 0.0 || destination.size.height < 0.0) {
        return 1;
    }

    const double ratio = output_scale / source_scale;
    const CpRect placement = {
        { destination.origin.x * output_scale, destination.origin.y * output_scale },
        { (double)sym_w * ratio, (double)sym_h * ratio }
    };
    if (!cp_isfinite(placement.origin.x) || !cp_isfinite(placement.origin.y) ||
        !cp_isfinite(placement.size.width) || !cp_isfinite(placement.size.height) ||
        cp_fabs(placement.origin.x) > 65536.0 || cp_fabs(placement.origin.y) > 65536.0 ||
        placement.size.width > 16384.0 || placement.size.height > 16384.0) {
        return 1;
    }
    *out_placement = placement;
    return 0;
}

#if !defined(CPDAY11_ICON_HOST_TEST)

/* -------------------------------------------------------------------------
 * Minimal Apple arm64 ABI declarations (zero Xcode/macOS SDK headers needed).
 * ------------------------------------------------------------------------- */
typedef struct objc_class *Class;
typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef struct objc_method *Method;
typedef void (*IMP)(void);

typedef const void *CFTypeRef;
typedef const struct __CFString *CFStringRef;
typedef unsigned long CFTypeID;

typedef double CGFloat;
typedef CpPoint CGPoint;
typedef CpSize CGSize;
typedef CpRect CGRect;
typedef struct CGImage *CGImageRef;
typedef struct CGColor *CGColorRef;
typedef struct CGColorSpace *CGColorSpaceRef;
typedef struct CGContext *CGContextRef;

struct cp_mach_header_64 {
    uint32_t magic;
    int32_t cputype;
    int32_t cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct cp_load_command {
    uint32_t cmd;
    uint32_t cmdsize;
};

struct cp_uuid_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint8_t uuid[16];
};

enum {
    CP_MH_MAGIC_64 = 0xfeedfacfu,
    CP_LC_UUID = 0x1bu,
    CP_RTLD_NOW = 0x2,
    CP_RTLD_LOCAL = 0x4,
    CP_O_WRONLY = 0x0001,
    CP_O_NONBLOCK = 0x0004,
    CP_O_NOCTTY = 0x20000,
    CP_STDERR_FILENO = 2,
    CP_CGColorSpaceModelRGB = 1,
    CP_kCGImageAlphaPremultipliedLast = 1u,
    CP_kCGBitmapByteOrder32Big = (4u << 12),
    CP_kCGBlendModeNormal = 0,
    CP_kCGInterpolationHigh = 3,
};

/* libSystem.B.dylib */
extern void *dlopen(const char *path, int mode);
extern const char *getprogname(void);
extern char *getenv(const char *name);
extern int strcmp(const char *a, const char *b);
extern int memcmp(const void *a, const void *b, size_t n);
extern int open(const char *path, int oflag, ...);
extern long write(int fd, const void *buf, size_t nbyte);
extern int close(int fd);
extern uint32_t _dyld_image_count(void);
extern const char *_dyld_get_image_name(uint32_t image_index);
extern const struct cp_mach_header_64 *_dyld_get_image_header(uint32_t image_index);
extern intptr_t _dyld_get_image_vmaddr_slide(uint32_t image_index);

/* libobjc.A.dylib */
extern Class objc_getClass(const char *name);
extern Class object_getClass(id obj);
extern Class class_getSuperclass(Class cls);
extern Method class_getInstanceMethod(Class cls, SEL name);
extern SEL sel_registerName(const char *str);
extern unsigned int method_getNumberOfArguments(Method m);
extern const char *method_getTypeEncoding(Method m);
extern IMP method_getImplementation(Method m);
extern IMP method_setImplementation(Method m, IMP imp);

/* CoreFoundation.framework */
extern CFTypeID CFGetTypeID(CFTypeRef cf);

/* CoreGraphics.framework */
extern const CFStringRef kCGColorSpaceSRGB;
extern CFTypeID CGColorGetTypeID(void);
extern CGColorSpaceRef CGColorSpaceCreateWithName(CFStringRef name);
extern int CGColorSpaceGetModel(CGColorSpaceRef space);
extern CGColorSpaceRef CGColorSpaceRetain(CGColorSpaceRef space);
extern void CGColorSpaceRelease(CGColorSpaceRef space);
extern CGColorRef CGColorCreate(CGColorSpaceRef space, const CGFloat *components);
extern void CGColorRelease(CGColorRef color);
extern size_t CGImageGetWidth(CGImageRef image);
extern size_t CGImageGetHeight(CGImageRef image);
extern CGColorSpaceRef CGImageGetColorSpace(CGImageRef image);
extern CGContextRef CGBitmapContextCreate(void *data, size_t width, size_t height,
                                          size_t bitsPerComponent, size_t bytesPerRow,
                                          CGColorSpaceRef space, uint32_t bitmapInfo);
extern CGImageRef CGBitmapContextCreateImage(CGContextRef context);
extern void CGContextClearRect(CGContextRef c, CGRect rect);
extern void CGContextSetBlendMode(CGContextRef c, int mode);
extern void CGContextDrawImage(CGContextRef c, CGRect rect, CGImageRef image);
extern void CGContextSetInterpolationQuality(CGContextRef c, int quality);
extern void CGContextSaveGState(CGContextRef c);
extern void CGContextClipToMask(CGContextRef c, CGRect rect, CGImageRef mask);
extern void CGContextSetFillColorWithColor(CGContextRef c, CGColorRef color);
extern void CGContextFillRect(CGContextRef c, CGRect rect);
extern void CGContextRestoreGState(CGContextRef c);
extern void CGContextRelease(CGContextRef c);

/* -------------------------------------------------------------------------
 * Verified iPadOS 17.7.11 (21H461, arm64) Framework Identity Pins
 * ------------------------------------------------------------------------- */
static const char kIconServicesPath[] =
    "/System/Library/PrivateFrameworks/IconServices.framework/IconServices";
static const uint8_t kIconServicesUUID[16] = {
    0x5b, 0xb7, 0x47, 0x3e, 0xda, 0x66, 0x36, 0x8e,
    0x9d, 0x87, 0x5b, 0x2a, 0xfd, 0x09, 0xe2, 0x80,
};
/* -[ISCompositor renderingMode]: ldr x0, [x0, #0x10]; ret */
static const uint64_t kRenderingModeVA = UINT64_C(0x1ad28a294);
static const uint8_t kRenderingModePrologue[8] = {
    0x00, 0x08, 0x40, 0xf9, 0xc0, 0x03, 0x5f, 0xd6,
};

static const char kCoreUIPath[] =
    "/System/Library/PrivateFrameworks/CoreUI.framework/CoreUI";
static const uint8_t kCoreUIUUID[16] = {
    0xd6, 0x29, 0x14, 0xc6, 0xc4, 0xdc, 0x3c, 0x00,
    0xa1, 0x75, 0xb5, 0x15, 0xa6, 0xb9, 0x01, 0xa3,
};
static const char kVariantTypeEncoding[] =
    "^{CGImage=}84@0:8d16^{CGImage=}24^{CGImage=}32{CGRect={CGPoint=dd}{CGSize=dd}}40B72d76";
static const uint64_t kCreateVariantVA = UINT64_C(0x1a318679c);
static const uint8_t kCreateVariantPrologue[16] = {
    0xff, 0x43, 0x02, 0xd1, 0xef, 0x3b, 0x01, 0x6d,
    0xed, 0x33, 0x02, 0x6d, 0xeb, 0x2b, 0x03, 0x6d,
};
static const uint64_t kOptionsVA = UINT64_C(0x1a3187744);
static const uint8_t kOptionsPrologue[16] = {
    0xe8, 0x6f, 0x25, 0x90, 0x08, 0xd1, 0x82, 0xb9,
    0x00, 0x68, 0x68, 0xf8, 0xc0, 0x03, 0x5f, 0xd6,
};
static const uint64_t kMonochromeFgVA = UINT64_C(0x1a3187d04);
static const uint8_t kMonochromeFgPrologue[8] = {
    0x00, 0x14, 0x40, 0xf9, 0xc0, 0x03, 0x5f, 0xd6,
};
static const uint64_t kCGColorVA = UINT64_C(0x1a31ac518);
static const uint8_t kCGColorPrologue[8] = {
    0x00, 0x04, 0x40, 0xf9, 0xc0, 0x03, 0x5f, 0xd6,
};

typedef CGImageRef (*VariantImp)(id, SEL, CGFloat, CGImageRef, CGImageRef, CGRect, bool, CGFloat);
typedef id (*ObjectGetter)(id, SEL);
typedef CGColorRef (*ColorGetter)(id, SEL);

static Class gVariantClass;
static Class gOptionsClass;
static Class gCFColorClass;
static VariantImp gOriginalVariant;
static ObjectGetter gGetOptions;
static ObjectGetter gGetForeground;
static ColorGetter gGetCGColor;
static SEL gOptionsSel;
static SEL gForegroundSel;
static SEL gCGColorSel;
static IMP gCGColorImp;

static void log_line(const char *msg)
{
    size_t len = 0;
    while (msg[len] != '\0') {
        ++len;
    }
    int fd = open("/dev/console", CP_O_WRONLY | CP_O_NOCTTY | CP_O_NONBLOCK);
    if (fd >= 0) {
        (void)write(fd, msg, len);
        (void)close(fd);
    } else {
        (void)write(CP_STDERR_FILENO, msg, len);
    }
}

static bool match_loaded_image_uuid(const char *target_path,
                                    const uint8_t expected_uuid[16],
                                    intptr_t *out_slide)
{
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char *path = _dyld_get_image_name(i);
        if (!path || strcmp(path, target_path) != 0) {
            continue;
        }
        const struct cp_mach_header_64 *hdr = _dyld_get_image_header(i);
        if (!hdr || hdr->magic != CP_MH_MAGIC_64 ||
            hdr->ncmds > 1024u || hdr->sizeofcmds > 65536u) {
            return false;
        }
        const uint8_t *at = (const uint8_t *)(hdr + 1);
        const uint8_t *end = at + hdr->sizeofcmds;
        unsigned uuid_matches = 0;
        for (uint32_t j = 0; j < hdr->ncmds; ++j) {
            if ((size_t)(end - at) < sizeof(struct cp_load_command)) {
                return false;
            }
            const struct cp_load_command *lc = (const struct cp_load_command *)at;
            if (lc->cmdsize < sizeof(*lc) || lc->cmdsize > (size_t)(end - at)) {
                return false;
            }
            if (lc->cmd == CP_LC_UUID) {
                if (lc->cmdsize != sizeof(struct cp_uuid_command)) {
                    return false;
                }
                const struct cp_uuid_command *uc = (const struct cp_uuid_command *)lc;
                if (memcmp(uc->uuid, expected_uuid, 16u) != 0) {
                    return false;
                }
                ++uuid_matches;
            }
            at += lc->cmdsize;
        }
        if (uuid_matches != 1u || at != end) {
            return false;
        }
        *out_slide = _dyld_get_image_vmaddr_slide(i);
        return true;
    }
    return false;
}

static Method verify_method(Class cls, const char *sel_name, unsigned expected_argc,
                            const char *expected_type, uintptr_t expected_addr,
                            const uint8_t *expected_prologue, size_t prologue_len)
{
    if (!cls) {
        return NULL;
    }
    Method m = class_getInstanceMethod(cls, sel_registerName(sel_name));
    if (!m || method_getNumberOfArguments(m) != expected_argc) {
        return NULL;
    }
    const char *actual_type = method_getTypeEncoding(m);
    if (!actual_type || strcmp(actual_type, expected_type) != 0) {
        return NULL;
    }
    IMP imp = method_getImplementation(m);
    if ((uintptr_t)imp != expected_addr) {
        return NULL;
    }
    if (memcmp((const void *)imp, expected_prologue, prologue_len) != 0) {
        return NULL;
    }
    return m;
}

static bool is_subclass_of(id object, Class expected)
{
    Class cls = object ? object_getClass(object) : NULL;
    for (unsigned depth = 0; cls && depth < 32u; ++depth) {
        if (cls == expected) {
            return true;
        }
        cls = class_getSuperclass(cls);
    }
    return false;
}

static unsigned long cpu_rendering_mode_imp(id self, SEL cmd)
{
    (void)self;
    (void)cmd;
    return 0ul;
}

static CGImageRef composite_graphic_variant_cpu(CGImageRef background,
                                                CGImageRef symbol,
                                                CGRect destination,
                                                CGFloat source_scale,
                                                CGFloat output_scale,
                                                CGColorRef foreground,
                                                bool disable_color_fill)
{
    if (!background || !symbol) {
        return NULL;
    }
    const size_t width = CGImageGetWidth(background);
    const size_t height = CGImageGetHeight(background);
    const size_t sym_w = CGImageGetWidth(symbol);
    const size_t sym_h = CGImageGetHeight(symbol);
    CGRect placement;
    if (cpday11_graphic_variant_calc_placement(width, height, sym_w, sym_h,
                                               destination, source_scale,
                                               output_scale, &placement) != 0) {
        return NULL;
    }

    CGColorSpaceRef colors = CGImageGetColorSpace(background);
    if (colors && CGColorSpaceGetModel(colors) == CP_CGColorSpaceModelRGB) {
        (void)CGColorSpaceRetain(colors);
    } else {
        colors = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    }
    if (!colors) {
        return NULL;
    }

    CGContextRef ctx = CGBitmapContextCreate(
        NULL, width, height, 8u, width * 4u, colors,
        CP_kCGImageAlphaPremultipliedLast | CP_kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(colors);
    if (!ctx) {
        return NULL;
    }

    const CGRect canvas = { { 0.0, 0.0 }, { (CGFloat)width, (CGFloat)height } };
    CGContextClearRect(ctx, canvas);
    CGContextSetBlendMode(ctx, CP_kCGBlendModeNormal);
    CGContextDrawImage(ctx, canvas, background);
    CGContextSetInterpolationQuality(ctx, CP_kCGInterpolationHigh);

    if (foreground && !disable_color_fill) {
        CGContextSaveGState(ctx);
        CGContextClipToMask(ctx, placement, symbol);
        CGContextSetFillColorWithColor(ctx, foreground);
        CGContextFillRect(ctx, placement);
        CGContextRestoreGState(ctx);
    } else {
        CGContextDrawImage(ctx, placement, symbol);
    }

    CGImageRef image = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    return image;
}

static CGImageRef cpu_graphic_variant_imp(id self, SEL cmd,
                                          CGFloat source_scale,
                                          CGImageRef background,
                                          CGImageRef symbol,
                                          CGRect destination,
                                          bool disable_color_fill,
                                          CGFloat output_scale)
{
    if (!is_subclass_of(self, gVariantClass)) {
        return gOriginalVariant(self, cmd, source_scale, background, symbol,
                                destination, disable_color_fill, output_scale);
    }

    CGColorRef tint = NULL;
    id options = gGetOptions(self, gOptionsSel);
    if (options) {
        if (!is_subclass_of(options, gOptionsClass)) {
            return gOriginalVariant(self, cmd, source_scale, background, symbol,
                                    destination, disable_color_fill, output_scale);
        }
        id color = gGetForeground(options, gForegroundSel);
        if (color && !disable_color_fill) {
            if (is_subclass_of(color, gCFColorClass) &&
                CFGetTypeID((CFTypeRef)color) == CGColorGetTypeID()) {
                tint = (CGColorRef)color;
            } else {
                Method m = class_getInstanceMethod(object_getClass(color), gCGColorSel);
                if (!m || method_getNumberOfArguments(m) != 2u ||
                    strcmp(method_getTypeEncoding(m), "^{CGColor=}16@0:8") != 0 ||
                    method_getImplementation(m) != gCGColorImp) {
                    return gOriginalVariant(self, cmd, source_scale, background, symbol,
                                            destination, disable_color_fill, output_scale);
                }
                tint = gGetCGColor(color, gCGColorSel);
            }
        }
    }

    return composite_graphic_variant_cpu(background, symbol, destination,
                                         source_scale, output_scale,
                                         tint, disable_color_fill);
}

static bool install_coreui_graphic_variant_hook(void)
{
    if (!dlopen(kCoreUIPath, CP_RTLD_NOW | CP_RTLD_LOCAL)) {
        log_line("CPDAY11_ICON_CPU coreui=refused-load\n");
        return false;
    }
    intptr_t slide = 0;
    if (!match_loaded_image_uuid(kCoreUIPath, kCoreUIUUID, &slide)) {
        log_line("CPDAY11_ICON_CPU coreui=refused-uuid\n");
        return false;
    }

    gVariantClass = objc_getClass("_CUIGraphicVariantVectorGlyph");
    gOptionsClass = objc_getClass("CUIVectorGlyphGraphicVariantOptions");
    Class color_class = objc_getClass("CUIColor");

    Method vm = verify_method(
        gVariantClass,
        "_createGraphicVariantImageAtScale:backgroundImage:symbolImage:destinationRect:disableColorFill:outputScale:",
        8u, kVariantTypeEncoding,
        (uintptr_t)(kCreateVariantVA + (uint64_t)slide),
        kCreateVariantPrologue, sizeof(kCreateVariantPrologue));
    Method om = verify_method(
        gVariantClass, "options", 2u, "@16@0:8",
        (uintptr_t)(kOptionsVA + (uint64_t)slide),
        kOptionsPrologue, sizeof(kOptionsPrologue));
    Method fm = verify_method(
        gOptionsClass, "monochromeForegroundColor", 2u, "@16@0:8",
        (uintptr_t)(kMonochromeFgVA + (uint64_t)slide),
        kMonochromeFgPrologue, sizeof(kMonochromeFgPrologue));
    Method cm = verify_method(
        color_class, "CGColor", 2u, "^{CGColor=}16@0:8",
        (uintptr_t)(kCGColorVA + (uint64_t)slide),
        kCGColorPrologue, sizeof(kCGColorPrologue));
    if (!vm || !om || !fm || !cm) {
        log_line("CPDAY11_ICON_CPU coreui=refused-abi\n");
        return false;
    }

    CGColorSpaceRef ref_space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    const CGFloat rgba[4] = { 0.0, 0.0, 0.0, 1.0 };
    CGColorRef ref_color = ref_space ? CGColorCreate(ref_space, rgba) : NULL;
    if (ref_space) {
        CGColorSpaceRelease(ref_space);
    }
    if (!ref_color) {
        log_line("CPDAY11_ICON_CPU coreui=refused-cfcolor\n");
        return false;
    }
    gCFColorClass = object_getClass((id)ref_color);
    CGColorRelease(ref_color);
    if (!gCFColorClass) {
        log_line("CPDAY11_ICON_CPU coreui=refused-cfcolor\n");
        return false;
    }

    gOptionsSel = sel_registerName("options");
    gForegroundSel = sel_registerName("monochromeForegroundColor");
    gCGColorSel = sel_registerName("CGColor");
    gGetOptions = (ObjectGetter)method_getImplementation(om);
    gGetForeground = (ObjectGetter)method_getImplementation(fm);
    gCGColorImp = method_getImplementation(cm);
    gGetCGColor = (ColorGetter)gCGColorImp;

    IMP before = method_getImplementation(vm);
    gOriginalVariant = (VariantImp)before;
    IMP previous = method_setImplementation(vm, (IMP)cpu_graphic_variant_imp);
    if (previous != before) {
        if (method_getImplementation(vm) == (IMP)cpu_graphic_variant_imp) {
            (void)method_setImplementation(vm, previous);
        }
        log_line("CPDAY11_ICON_CPU coreui=refused-race\n");
        return false;
    }
    return method_getImplementation(vm) == (IMP)cpu_graphic_variant_imp;
}

__attribute__((constructor))
static void cpday11_icon_cpu_init(void)
{
    const char *proc = getprogname();
    if (!proc || strcmp(proc, "iconservicesagent") != 0) {
        return;
    }
    const char *disable = getenv("CPDAY11_ICON_CPU_DISABLE");
    if (disable && strcmp(disable, "1") == 0) {
        log_line("CPDAY11_ICON_CPU status=disabled\n");
        return;
    }

    if (!dlopen(kIconServicesPath, CP_RTLD_NOW | CP_RTLD_LOCAL)) {
        log_line("CPDAY11_ICON_CPU iconservices=refused-load\n");
        return;
    }
    intptr_t is_slide = 0;
    if (!match_loaded_image_uuid(kIconServicesPath, kIconServicesUUID, &is_slide)) {
        log_line("CPDAY11_ICON_CPU iconservices=refused-uuid\n");
        return;
    }

    Class compositor = objc_getClass("ISCompositor");
    Method rm = verify_method(
        compositor, "renderingMode", 2u, "Q16@0:8",
        (uintptr_t)(kRenderingModeVA + (uint64_t)is_slide),
        kRenderingModePrologue, sizeof(kRenderingModePrologue));
    if (!rm) {
        log_line("CPDAY11_ICON_CPU iconservices=refused-abi\n");
        return;
    }

    IMP before = method_getImplementation(rm);
    IMP previous = method_setImplementation(rm, (IMP)cpu_rendering_mode_imp);
    if (previous != before) {
        if (method_getImplementation(rm) == (IMP)cpu_rendering_mode_imp) {
            (void)method_setImplementation(rm, previous);
        }
        log_line("CPDAY11_ICON_CPU iconservices=refused-race\n");
        return;
    }
    if (method_getImplementation(rm) != (IMP)cpu_rendering_mode_imp) {
        log_line("CPDAY11_ICON_CPU iconservices=superseded\n");
        return;
    }

    if (install_coreui_graphic_variant_hook()) {
        log_line("CPDAY11_ICON_CPU status=installed mode=0 coreui=cgbitmap\n");
    } else {
        log_line("CPDAY11_ICON_CPU status=partial mode=0 coreui=off\n");
    }
}

#endif /* !CPDAY11_ICON_HOST_TEST */
