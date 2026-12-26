// nvmtltest.m - checks the GTX 1050 as a Metal device on macOS 14. Asks Metal the way any app does.
//   clang -O2 -fobjc-arc nvmtltest.m -o nvmtltest -framework Metal -framework Foundation
//   nvmtltest <picture.bmp>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <signal.h>
#include <unistd.h>

static const char *gStep = "start";
static int gOk;
static void late(int s) {
    (void)s;
    static const char a[] = "\nGPU_METAL_STOPPED  no answer for 60 seconds, during: ";
    write(1, a, sizeof a - 1); write(1, gStep, strlen(gStep)); write(1, "\n", 1);
    _exit(3);
}
static void begin(const char *s) { gStep = s; alarm(60); printf("%-34s", s); fflush(stdout); }
static void ok(const char *fmt, ...) {
    va_list a; va_start(a, fmt); printf("ok   "); vprintf(fmt, a); printf("\n"); va_end(a);
    fflush(stdout); gOk++;
}
static int bad(NSString *why) {
    printf("WRONG\n   %s\nGPU_METAL_WRONG  at: %s (%d parts were right)\n", why.UTF8String, gStep, gOk);
    return 1;
}

static NSString *const kSource = @
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"kernel void sums(device uint *out [[buffer(0)]], constant uint &k [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
"    out[i] = i * k + 7;\n"
"}\n"
"struct V { float4 pos [[position]]; float4 color; };\n"
"vertex V vmain(uint i [[vertex_id]], constant float4 *p [[buffer(0)]], constant float4 *c [[buffer(1)]]) {\n"
"    V v; v.pos = p[i]; v.color = c[i]; return v;\n"
"}\n"
"fragment float4 fmain(V v [[stage_in]]) { return v.color; }\n";

static int save(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint8_t hd[54] = { 'B', 'M' };
    const uint32_t size = 54 + w * h * 4, off = 54, ih = 40;
    const int32_t sw = (int32_t)w, sh = -(int32_t)h;
    memcpy(hd + 2, &size, 4); memcpy(hd + 10, &off, 4); memcpy(hd + 14, &ih, 4);
    memcpy(hd + 18, &sw, 4); memcpy(hd + 22, &sh, 4); hd[26] = 1; hd[28] = 32;
    const int good = fwrite(hd, 54, 1, f) == 1 && fwrite(bgra, (size_t)w * h * 4, 1, f) == 1;
    return fclose(f) == 0 && good ? 0 : -1;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        const char *path = argc > 1 ? argv[1] : "gtx1050-metal.bmp";
        signal(SIGALRM, late);
        NSError *e = nil;

        begin("Metal lists the card");
        id<MTLDevice> dev = nil;
        NSMutableString *all = [NSMutableString string];
        for (id<MTLDevice> d in MTLCopyAllDevices()) {
            [all appendFormat:@"%@%@", all.length ? @", " : @"", d.name];
            if ([d.name.lowercaseString containsString:@"nvidia"]) dev = d;
        }
        if (!dev) return bad([NSString stringWithFormat:@"Metal only lists: %@", all.length ? all : @"nothing"]);
        ok("%s", all.UTF8String);

        begin("Shaders compile");
        id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&e];
        if (!lib) return bad(e.localizedDescription ?: @"no library");
        ok("");

        begin("Compute");
        id<MTLCommandQueue> q = [dev newCommandQueue];
        id<MTLFunction> fn = [lib newFunctionWithName:@"sums"];
        id<MTLComputePipelineState> cp = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
        if (!q || !cp) return bad(e.localizedDescription ?: @"no queue or pipeline");
        const uint32_t N = 65536, k = 13;
        id<MTLBuffer> buf = [dev newBufferWithLength:N * 4 options:MTLResourceStorageModeShared];
        if (!buf) return bad(@"no buffer");
        memset(buf.contents, 0xee, N * 4);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
        [ce setComputePipelineState:cp];
        [ce setBuffer:buf offset:0 atIndex:0];
        [ce setBytes:&k length:4 atIndex:1];
        [ce dispatchThreads:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [ce endEncoding];
        [cb commit]; [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return bad(cb.error.localizedDescription ?: @"did not complete");
        const uint32_t *r = buf.contents;
        for (uint32_t i = 0; i < N; i++)
            if (r[i] != i * k + 7) return bad([NSString stringWithFormat:@"value %u is %u, should be %u", i, r[i], i * k + 7]);
        ok("%u values", N);

        begin("Draw a triangle");
        const uint32_t W = 640, H = 480;
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"vmain"];
        rd.fragmentFunction = [lib newFunctionWithName:@"fmain"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> rp = [dev newRenderPipelineStateWithDescriptor:rd error:&e];
        id<MTLBuffer> back = [dev newBufferWithLength:W * H * 4 options:MTLResourceStorageModeShared];
        if (!tex || !rp || !back) return bad(e.localizedDescription ?: @"no texture, pipeline or buffer");
        memset(back.contents, 0xee, W * H * 4);
        const float pos[12] = { 0, 0.8f, 0, 1,  0.8f, -0.8f, 0, 1,  -0.8f, -0.8f, 0, 1 };
        const float col[12] = { 1, 0, 0, 1,  0, 1, 0, 1,  0, 0, 1, 1 };
        MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
        pd.colorAttachments[0].texture = tex;
        pd.colorAttachments[0].loadAction = MTLLoadActionClear;
        pd.colorAttachments[0].storeAction = MTLStoreActionStore;
        pd.colorAttachments[0].clearColor = MTLClearColorMake(0.2, 0.2, 0.2, 1);
        cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:pd];
        [re setRenderPipelineState:rp];
        [re setVertexBytes:pos length:sizeof pos atIndex:0];
        [re setVertexBytes:col length:sizeof col atIndex:1];
        [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [re endEncoding];
        id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
        [be copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                   toBuffer:back destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4];
        [be endEncoding];
        [cb commit]; [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return bad(cb.error.localizedDescription ?: @"did not complete");
        const uint8_t *px = back.contents;
        if (save(path, px, W, H)) printf("(could not save the picture) ");
        // B G R A. The corner keeps the clear colour; near each corner of the triangle its own colour is the strongest.
        const uint8_t *c = px, *t = px + (70 * W + W / 2) * 4, *br = px + (420 * W + 550) * 4, *bl = px + (420 * W + 90) * 4;
        const BOOL corner = c[0] > 48 && c[0] < 54 && c[1] == c[0] && c[2] == c[0] && c[3] == 255;
        const BOOL red = t[2] > 200 && t[1] < 60 && t[0] < 60, green = br[1] > 180 && br[2] < 60, blue = bl[0] > 180 && bl[2] < 60;
        if (!corner || !red || !green || !blue)
            return bad([NSString stringWithFormat:@"colours (B G R): corner %d %d %d, top %d %d %d, right %d %d %d, left %d %d %d",
                        c[0], c[1], c[2], t[0], t[1], t[2], br[0], br[1], br[2], bl[0], bl[1], bl[2]]);
        ok("%s", path);
        alarm(0);
        printf("GPU_METAL_OK  %s is a working Metal device\n", dev.name.UTF8String);
    }
    return 0;
}
