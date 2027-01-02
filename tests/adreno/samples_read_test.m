/* What a pass has left in a texture of 4 samples per pixel: read by another pass as texture2d_ms and, as MoltenVK does, as texture2d, copied, and resolved. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
enum {W=64};
int main(void){@autoreleasepool{
 id<MTLDevice> dev=MTLCreateSystemDefaultDevice(); NSError*e=nil;
 NSString*s=@"#include <metal_stdlib>\nusing namespace metal;\nstruct V{float4 p[[position]];float2 t;};\n"
 "vertex V tri(uint i[[vertex_id]]){return {float4(i==1?1:-1,i==2?1:-1,0,1),0};}\n"
 "vertex V full(uint i[[vertex_id]]){float2 p=float2(i&1,i>>1);return {float4(p*4-1,0,1),float2(p.x*2,1-p.y*2)};}\n"
 "fragment float4 one(){return float4(1,.5,.25,1);}\n"
 "fragment float4 plain(V v[[stage_in]],texture2d<float> t[[texture(0)]]){constexpr sampler s(filter::nearest);return t.sample(s,v.t);}\n"
 "fragment float4 each(V v[[stage_in]],texture2d_ms<float> t[[texture(0)]],uint k[[sample_id]]){return t.read(uint2(v.p.xy),k);}\n"
 "fragment float4 mean(V v[[stage_in]],texture2d_ms<float> t[[texture(0)]]){float4 c=0;for(uint k=0;k<t.get_num_samples();k++)c+=t.read(uint2(v.p.xy),k);return c/t.get_num_samples();}\n";
 id<MTLLibrary> l=[dev newLibraryWithSource:s options:nil error:&e]; if(!l){puts(e.description.UTF8String);return 1;}
 id<MTLCommandQueue> q=[dev newCommandQueue]; int bad=0;
 MTLPixelFormat F[]={MTLPixelFormatR8Unorm,MTLPixelFormatRGBA8Unorm};
 for(int f=0;f<2;f++) for(int m=0;m<6;m++){ const MTLPixelFormat pf=F[f]; /* 0 plain->ms->resolve 1 plain->single 2 each->ms->resolve 3 mean->single 4 direct resolve */
  MTLTextureDescriptor*td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:W height:W mipmapped:NO]; td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead; id<MTLTexture> out=[dev newTextureWithDescriptor:td];
  td.textureType=MTLTextureType2DMultisample;td.sampleCount=4;td.storageMode=MTLStorageModePrivate; id<MTLTexture> a=[dev newTextureWithDescriptor:td],b=[dev newTextureWithDescriptor:td];
  id<MTLRenderPipelineState>(^pso)(NSString*,NSString*,int)=^(NSString*v,NSString*fs,int n){MTLRenderPipelineDescriptor*d=[MTLRenderPipelineDescriptor new];d.vertexFunction=[l newFunctionWithName:v];d.fragmentFunction=[l newFunctionWithName:fs];d.colorAttachments[0].pixelFormat=pf;d.rasterSampleCount=n;NSError*e=nil;id p=[dev newRenderPipelineStateWithDescriptor:d error:&e];if(!p)puts(e.description.UTF8String);return p;};
  id<MTLCommandBuffer> cb=[q commandBuffer];
  id<MTLRenderCommandEncoder>(^enc)(id<MTLTexture>,MTLLoadAction,MTLStoreAction,id<MTLTexture>)=^(id<MTLTexture> t,MTLLoadAction la,MTLStoreAction sa,id<MTLTexture> r){MTLRenderPassDescriptor*p=[MTLRenderPassDescriptor new];p.colorAttachments[0].texture=t;p.colorAttachments[0].loadAction=la;p.colorAttachments[0].storeAction=sa;p.colorAttachments[0].resolveTexture=r;return [cb renderCommandEncoderWithDescriptor:p];};
  id<MTLRenderCommandEncoder> en=enc(a,MTLLoadActionClear,MTLStoreActionStore,nil);[en setRenderPipelineState:pso(@"tri",@"one",4)];[en drawPrimitives:3 vertexStart:0 vertexCount:3];[en endEncoding];
  int ms=m==0||m==2; if(m<4){ en=enc(ms?b:out,MTLLoadActionLoad,MTLStoreActionStore,nil);[en setRenderPipelineState:pso(@"full",m<2?@"plain":m==2?@"each":@"mean",ms?4:1)];[en setFragmentTexture:a atIndex:0];[en drawPrimitives:3 vertexStart:0 vertexCount:3];[en endEncoding]; }
  if(m==5){id<MTLBlitCommandEncoder> x=[cb blitCommandEncoder];[x copyFromTexture:a sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,W,1) toTexture:b destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];[x endEncoding];ms=1;}
  if(ms||m==4) [enc(ms?b:a,MTLLoadActionLoad,MTLStoreActionMultisampleResolve,out) endEncoding];
  [cb commit];[cb waitUntilCompleted]; int bpp=f?4:1; unsigned char px[W*W*4]; memset(px,0,sizeof px);[out getBytes:px bytesPerRow:W*bpp fromRegion:MTLRegionMake2D(0,0,W,W) mipmapLevel:0];
  int lit=0,half=0,sum=0;for(int i=0;i<W*W;i++){int v=px[i*bpp];lit+=v==255;half+=v>0&&v<255;sum+=v;}
  static const char *const names[]={"read as texture2d into 4 samples","read as texture2d","samples read one by one","average made by the function","resolved by the pass","copied"};
  const int ok=cb.status==4&&lit==2016&&half==64&&abs(sum-522272)<200; bad+=!ok;
  printf("%s format %d, %s: %d full, %d between, sum %d, status %ld\n",ok?"ok  ":"FAIL",(int)pf,names[m],lit,half,sum,(long)cb.status);
 }
 printf("%d failed\n",bad); return bad!=0;}}
