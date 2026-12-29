#include "internal_shaders.hpp"
#include "copy_rules.hpp"
#include "starlet/gx/efb_format.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace starlet::gx::gl {
namespace {
// Internal shaders address EFB rows from the top, as GX does, through GX_EFB_TOP. reads_efb: texelFetch takes EFB
// pixels.
void define_efb(const EfbShape& efb, GlesDrawPipeline& pipeline, bool reads_efb) {
    const auto end = pipeline.fragment.find('\n') + 1;
    pipeline.fragment.insert(end, "#define GX_EFB_TOP " + std::to_string(efb.height - 1) + "\n#define GX_STRIP_TOP " +
                                      std::to_string(efb.strip_height - 1) + "\n");
    if (reads_efb && efb.divisor > 1)
        pipeline.fragment.insert(end, "#define texelFetch(image,pixel,lod) texelFetch(image,(pixel)/" +
                                          std::to_string(efb.divisor) + ",lod)\n");
}

std::string size_glsl(int width, int height) {
    return "const highp vec2 uEfb=vec2(" + std::to_string(width) + ".0," + std::to_string(height) + ".0);\n";
}

std::string efb_size_glsl(const EfbShape& efb) { return size_glsl(efb.width, efb.height); }

// Encodes a texel to its copy format and decodes it. Needs FORMAT, RGBA6 and LUMINANCE defined.
constexpr const char* decode_copy = R"GLSL(int e4(int v){return v*17;}
int e5(int v){return (v<<3)|(v>>2);}
int e6(int v){return (v<<2)|(v>>4);}
vec4 decode(ivec4 c){
 int alpha=RGBA6!=0?c.a:255;const int f=FORMAT;ivec4 d;
 if(f==0){int v=((LUMINANCE!=0?(257*c.r+504*c.g+98*c.b+16000)/1000:c.r)>>4)*17;d=ivec4(v);}
 else if(f==2){int i=((LUMINANCE!=0?(257*c.r+504*c.g+98*c.b+16000)/1000:c.r)>>4)*17;d=ivec4(i,i,i,(alpha>>4)*17);}
 else if(f==3||f==11||f==12){int i=LUMINANCE!=0?(257*c.r+504*c.g+98*c.b+16000)/1000:(f==12?c.g:c.r);d=ivec4(i,i,i,f==3?alpha:(f==11?c.g:c.b));}
 else if(f==1||f>=7){int v=f==7?alpha:(LUMINANCE!=0?(257*c.r+504*c.g+98*c.b+16000)/1000:(f==1?c.r:c[clamp(f-8,0,2)]));d=ivec4(v);}
 else if(f==4)d=ivec4(e5(c.r>>3),e6(c.g>>2),e5(c.b>>3),255);
 else if(f==5){if(alpha>=224)d=ivec4(e5(c.r>>3),e5(c.g>>3),e5(c.b>>3),255);else{int a=alpha>>5;d=ivec4(e4(c.r>>4),e4(c.g>>4),e4(c.b>>4),(a<<5)|(a<<2)|(a>>1));}}
 else d=ivec4(c.rgb,alpha);
 return vec4(d)/255.0;
}
)GLSL";

std::string fast_copy_fragment(const EfbShape& efb, const TextureCopy& p) {
    std::string value;
    if (p.format == 6) value = "c";
    else if (p.format == 4) value = "vec4(c.rgb,1.0)";
    else if (p.format == 7) value = "vec4(c.a)";
    else if (p.luminance) value = "vec4(dot(c.rgb,vec3(0.257,0.504,0.098))+16.0/255.0)";
    else value = std::string("vec4(c.") + "rrgb"[p.format == 1 ? 0 : p.format - 7] + ")";
    return std::string(
               "#version 310 es\nprecision mediump float;\nuniform mediump sampler2D uImage;\nuniform highp vec3 uRect;\n"
               "layout(location=0) out vec4 color;\n") +
           efb_size_glsl(efb) +
           "void main(){\n"
           " highp vec2 p=vec2(uRect.x+uRect.z*gl_FragCoord.x,uEfb.y-uRect.y-uRect.z*gl_FragCoord.y)/uEfb;\n"
           " vec4 c=texture(uImage,p);\n" +
           (p.rgba6 ? "" : " c.a=1.0;\n") + " color=" + value + ";\n}\n";
}

// Outputs 1 to count - 1 get the same value.
std::string with_outputs(std::string fragment, unsigned count) {
    const std::string output = "layout(location=0) out vec4 color;\n";
    const auto declared = fragment.find(output);
    const auto end = fragment.rfind('}');
    if (declared == std::string::npos || end == std::string::npos || end < declared)
        throw std::logic_error("texture-copy program without its output");
    std::string declarations, copies;
    for (unsigned i = 1; i < count; ++i) {
        declarations += "layout(location=" + std::to_string(i) + ") out vec4 color" + std::to_string(i) + ";\n";
        copies += " color" + std::to_string(i) + "=color;\n";
    }
    fragment.insert(end, copies);
    fragment.insert(declared + output.size(), declarations);
    return fragment;
}

GlesDrawPipeline resident_pipeline(const EfbShape& efb, std::uint32_t mode, unsigned count) {
    const TextureCopy p = CopyRules::copy_of_mode(mode);
    const bool fast = mode & CopyRules::copy_mode_fast, below = p.split;
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    // As decode_texture_copy.
    if (fast) pipeline.fragment = fast_copy_fragment(efb, p);
    else
        pipeline.fragment = "#version 310 es\nprecision highp float;\nprecision highp int;\n#define FORMAT " +
                            std::to_string(int(p.format)) + "\n#define HALF " + std::to_string(int(p.half_scale)) +
                            "\n#define RGBA6 " + std::to_string(int(p.rgba6)) + "\n#define LUMINANCE " +
                            std::to_string(int(p.luminance)) + "\n#define DEPTH " + std::to_string(int(p.depth)) +
                            "\n#define FILTER " + std::to_string(int(p.filtered())) + "\n#define SPLIT " +
                            std::to_string(int(below)) + R"GLSL(
uniform highp sampler2D uImage;
#if SPLIT
uniform highp sampler2D uStrip;
#endif
uniform ivec2 uRect;
#if FILTER
uniform ivec3 uFilter;
uniform ivec2 uRows;
#endif
layout(location=0) out vec4 color;
ivec4 efb(int x,int y){
#if SPLIT
 vec4 t=y>GX_EFB_TOP?texelFetch(uStrip,ivec2(x,GX_STRIP_TOP+GX_EFB_TOP+1-y),0):texelFetch(uImage,ivec2(x,GX_EFB_TOP-y),0);
#else
 vec4 t=texelFetch(uImage,ivec2(x,GX_EFB_TOP-y),0);
#endif
#if DEPTH
 uint z=uint(roundEven(t.r*16777215.0));return ivec4(int(z>>16u),int((z>>8u)&255u),int(z&255u),255);
#else
 return ivec4(floor(t*255.0+0.5));
#endif
}
#if FILTER
// The vertical filter weighs each source row with its neighbours before any reduction.
ivec4 weigh(ivec4 above,ivec4 c,ivec4 below){
 ivec3 v=((above.rgb*uFilter.x+c.rgb*uFilter.y+below.rgb*uFilter.z)>>6)&0x1ff;
 return ivec4(min(v,ivec3(255)),c.a);
}
#endif
ivec4 source(int x,int y){
 ivec4 c=efb(x,y);
#if FILTER
 c=weigh(efb(x,clamp(y-1,uRows.x,uRows.y)),c,efb(x,clamp(y+1,uRows.x,uRows.y)));
#endif
 return c;
}
#if HALF && FILTER
// Rows y and y+1 lie in the copied rectangle, inside uRows: their filters share two texels.
ivec4 pair(int x,int y){
 ivec4 a=efb(x,clamp(y-1,uRows.x,uRows.y)),b=efb(x,y),c=efb(x,y+1),d=efb(x,clamp(y+2,uRows.x,uRows.y));
 return weigh(a,b,c)+weigh(b,c,d);
}
#endif
)GLSL" + std::string(decode_copy) +
                            R"GLSL(void main(){
 ivec2 o=ivec2(gl_FragCoord.xy);int x=uRect.x+o.x*(HALF+1);int y=uRect.y+o.y*(HALF+1);
#if HALF && FILTER
 ivec4 c=(pair(x,y)+pair(x+1,y))/4;
#else
 ivec4 c=source(x,y);
#if HALF
 c=(c+source(x+1,y)+source(x,y+1)+source(x+1,y+1))/4;
#endif
#endif
 color=decode(c);
})GLSL";
    if (count > 1) pipeline.fragment = with_outputs(pipeline.fragment, count);
    define_efb(efb, pipeline, true);
    return pipeline;
}

GlesDrawPipeline strip_pipeline(std::uint32_t mode, unsigned count) {
    const TextureCopy p = CopyRules::copy_of_mode(mode);
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    std::string outputs, body;
    for (unsigned i = 0; i < count; ++i) {
        const auto n = std::to_string(i);
        outputs += "layout(location=" + n + ") out vec4 color" + n + ";\n";
        const auto texel = "texelFetch(uStrip,uOrigins[" + n + "]+o,0)";
        body += " color" + n + "=" + (mode ? "decode(ivec4(floor(" + texel + "*255.0+0.5)))" : texel) + ";\n";
    }
    pipeline.fragment =
        "#version 310 es\nprecision highp float;\nprecision highp int;\nuniform highp sampler2D uStrip;\nuniform ivec2 uOrigins[" +
        std::to_string(count) + "];\n" + outputs;
    if (mode)
        pipeline.fragment += "#define FORMAT " + std::to_string(int(p.format)) + "\n#define RGBA6 " +
                             std::to_string(int(p.rgba6)) + "\n#define LUMINANCE " + std::to_string(int(p.luminance)) +
                             "\n" + decode_copy;
    pipeline.fragment += "void main(){\n ivec2 o=ivec2(gl_FragCoord.xy)*ivec2(1,-1);\n" + body + "}";
    return pipeline;
}

GlesDrawPipeline tiles_pipeline() {
    GlesDrawPipeline p;
    p.vertex = fullscreen_vertex;
    p.fragment =
        "#version 310 es\nprecision highp float;\nprecision highp int;\nuniform highp sampler2D uTiles;\nuniform int uShift;\n"
        "layout(location=0) out vec4 color;\nvoid main(){color=texelFetch(uTiles,ivec2(gl_FragCoord.xy)+ivec2(uShift,0),0);}";
    return p;
}

GlesDrawPipeline display_copy_pipeline(const EfbShape& efb) {
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = R"GLSL(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D uImage;
uniform ivec4 uGeometry;
uniform ivec4 uFilter;
layout(location=0) out vec4 color;
ivec3 sampleRgb(int x,int y){return ivec3(floor(texelFetch(uImage,ivec2(x,GX_EFB_TOP-y),0).rgb*255.0+0.5));}
ivec3 filtered(int x,int y){
 x=clamp(x,uGeometry.x,uGeometry.x+uGeometry.z-1);
 int top=((uFilter.w&1)!=0)?uGeometry.y:0;
 int bottom=((uFilter.w&2)!=0)?uGeometry.y+uGeometry.w-1:GX_EFB_TOP;
 ivec3 sum=sampleRgb(x,clamp(y-1,top,bottom))*uFilter.x+sampleRgb(x,y)*uFilter.y+sampleRgb(x,clamp(y+1,top,bottom))*uFilter.z;
 ivec3 c=clamp(sum/64,ivec3(0),ivec3(255));
 return ivec3((257*c.r+504*c.g+98*c.b+16000)/1000,
              (-148*c.r-291*c.g+439*c.b+128000)/1000,
              (439*c.r-368*c.g-71*c.b+128000)/1000);
}
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy);int x=uGeometry.x+p.x*2;int y=uGeometry.y+p.y;
 ivec3 l=filtered(x-1,y),m=filtered(x,y),r=filtered(x+1,y);
 color=vec4(m.x,(l.y+2*m.y+r.y)/4,r.x,(l.z+2*m.z+r.z)/4)/255.0;
})GLSL";
    define_efb(efb, pipeline, true);
    return pipeline;
}

GlesDrawPipeline display_present_pipeline(const EfbShape& efb) {
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = R"GLSL(#version 310 es
precision highp float;
precision highp int;
uniform sampler2D uImage;
uniform ivec4 uSource;
uniform ivec4 uDestination;
layout(location=0) out vec4 color;
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy)-uDestination.xy;
 ivec2 n=(p*2+1)*uSource.xy,d=uDestination.zw*2;
 // n/d without a per-pixel integer division (see the RGB presentation).
 ivec2 source=ivec2(vec2(n)/vec2(d));
 source+=ivec2(lessThanEqual((source+1)*d,n))-ivec2(greaterThan(source*d,n));source.y=uSource.y-1-source.y;
 ivec4 a=ivec4(floor(texelFetch(uImage,ivec2(source.x/2,source.y),0)*255.0+0.5));
 ivec4 b=ivec4(floor(texelFetch(uImage,ivec2(min(source.x/2+1,uSource.x/2-1),source.y),0)*255.0+0.5));
 int y=2*(((source.x&1)!=0?a.b:a.r)-16);
 int u=((source.x&1)!=0?a.g+b.g:2*a.g)-256;
 int v=((source.x&1)!=0?a.a+b.a:2*a.a)-256;
 ivec3 c=clamp(max(ivec3(0),ivec3(1164*y+1596*v,1164*y-392*u-813*v,1164*y+2017*u)+1000)/2000,ivec3(0),ivec3(255));
 color=vec4(vec3(c)/255.0,1.0);
})GLSL";
    define_efb(efb, pipeline, false);
    return pipeline;
}

GlesDrawPipeline rgb_copy_taps_pipeline(const EfbShape& efb) {
    // A symmetric filter (a, 64 - 2a, a) is two bilinear lookups 2a/64 rows above and below. Clamping matches at
    // the EFB edges.
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = "#version 310 es\nprecision mediump float;\nuniform mediump sampler2D uImage;\n"
                        "uniform highp vec3 uTaps;\nlayout(location=0) out vec4 color;\n" +
                        efb_size_glsl(efb) +
                        "void main(){\n"
                        " highp vec2 p=vec2(uTaps.x+gl_FragCoord.x,uEfb.y-uTaps.y-gl_FragCoord.y)/uEfb;\n"
                        " highp vec2 d=vec2(0.0,uTaps.z/uEfb.y);\n"
                        " color=vec4(0.5*(texture(uImage,p+d).rgb+texture(uImage,p-d).rgb),1.0);\n}\n";
    return pipeline;
}

GlesDrawPipeline rgb_copy_pipeline(const EfbShape& efb) {
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = R"GLSL(#version 310 es
precision mediump float;
precision highp int;
uniform sampler2D uImage;
uniform ivec4 uGeometry;
uniform ivec4 uFilter;
layout(location=0) out vec4 color;
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy);int x=uGeometry.x+p.x;int y=uGeometry.y+p.y;
 int top=((uFilter.w&1)!=0)?uGeometry.y:0;
 int bottom=((uFilter.w&2)!=0)?uGeometry.y+uGeometry.w-1:GX_EFB_TOP;
 vec3 sum=texelFetch(uImage,ivec2(x,GX_EFB_TOP-clamp(y-1,top,bottom)),0).rgb*float(uFilter.x)+
          texelFetch(uImage,ivec2(x,GX_EFB_TOP-y),0).rgb*float(uFilter.y)+
          texelFetch(uImage,ivec2(x,GX_EFB_TOP-clamp(y+1,top,bottom)),0).rgb*float(uFilter.z);
 color=vec4(clamp(sum/64.0,0.0,1.0),1.0);
})GLSL";
    define_efb(efb, pipeline, true);
    return pipeline;
}

GlesDrawPipeline rgb_present_pipeline(const EfbShape& efb) {
    // As a nearest blit, with rows flipped. The interpolated coordinate avoids per-pixel integer work.
    GlesDrawPipeline pipeline;
    pipeline.vertex =
        "#version 310 es\nout highp vec2 vSource;\nvoid main(){vec2 "
        "p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.0,1.0);vSource=vec2(p.x,1.0-p.y);}";
    pipeline.fragment = R"GLSL(#version 310 es
precision mediump float;
uniform mediump sampler2D uImage;
in highp vec2 vSource;
layout(location=0) out vec4 color;
void main(){
 color=vec4(texture(uImage,vSource).rgb,1.0);
})GLSL";
    define_efb(efb, pipeline, false);
    return pipeline;
}

GlesDrawPipeline clear_pipeline(const EfbShape& efb) {
    GlesDrawPipeline p;
    p.vertex = fullscreen_vertex;
    p.fragment =
        "#version 310 es\nprecision highp float;precision highp int;\nuniform ivec4 uClear[16];layout(location=0) out vec4 color;\nvoid main(){ivec2 p=ivec2(gl_FragCoord.xy);int i=((GX_EFB_TOP-p.y)&3)*4+(p.x&3);color=vec4(uClear[i])/255.0;}";
    define_efb(efb, p, false);
    return p;
}

GlesDrawPipeline efb_format_pipeline() {
    GlesDrawPipeline p;
    p.vertex = fullscreen_vertex;
    p.fragment =
        "#version 310 es\nprecision highp float;precision highp int;\nuniform sampler2D uImage;uniform bool uFromRgba6;layout(location=0)out vec4 color;\n";
    p.fragment += efb_format_glsl();
    p.fragment +=
        "void main(){uvec4 c=uvec4(floor(texelFetch(uImage,ivec2(gl_FragCoord.xy),0)*255.0+0.5));color=vec4(gx_reinterpret_efb(c,uFromRgba6))/255.0;}";
    return p;
}

GlesDrawPipeline tile_pack_pipeline() {
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = R"GLSL(#version 310 es
precision highp float;
precision highp int;
uniform highp sampler2D uCopy;
uniform ivec2 uOrigin;
layout(location=0) out vec4 color;
void main(){
 ivec2 o=ivec2(gl_FragCoord.xy)-uOrigin;int b=o.x*4;
 ivec2 t=ivec2((b>>5)*8+(b&7),o.y*4+((b&31)>>3));
 color=vec4(texelFetch(uCopy,t,0).r,texelFetch(uCopy,t+ivec2(1,0),0).r,texelFetch(uCopy,t+ivec2(2,0),0).r,texelFetch(uCopy,t+ivec2(3,0),0).r);
})GLSL";
    return pipeline;
}

GlesDrawPipeline efb_pack_pipeline(bool with_color) {
    GlesDrawPipeline p;
    p.vertex = fullscreen_vertex;
    p.fragment =
        std::string("#version 310 es\nprecision highp float;precision highp int;uniform highp sampler2D uDepth;"
                    "uniform ivec3 uPosition;layout(location=0)out vec4 depth;\n") +
        (with_color ? "uniform highp sampler2D uColor;layout(location=1)out vec4 color;\n" : "") +
        "void main(){ivec2 p=uPosition.xy+ivec2(gl_FragCoord.xy)*uPosition.z;"
        "uint z=uint(roundEven(texelFetch(uDepth,p,0).r*16777215.0));"
        "depth=vec4(uvec4((z>>16u)&255u,(z>>8u)&255u,z&255u,255u))/255.0;" +
        (with_color ? "color=texelFetch(uColor,p,0);" : "") + "}";
    return p;
}

GlesDrawPipeline bloom_pipeline(const EfbShape& efb, unsigned index) {
    const auto sizes = bloom_sizes(efb);
    const std::string header = "#version 310 es\nprecision highp float;\nuniform highp sampler2D uImage;\n"
                               "layout(location=0) out vec4 color;\n";
    // The 4x4 box of an EFB block, where its I8 luminance exceeds the threshold.
    const std::string mask =
        header + efb_size_glsl(efb) +
        "uniform float uThreshold;\nvoid main(){\n"
        " vec2 base=floor(gl_FragCoord.xy)*4.0;vec2 texel=1.0/uEfb;\n"
        " vec3 c=(texture(uImage,(base+vec2(1.0,1.0))*texel).rgb+texture(uImage,(base+vec2(3.0,1.0))*texel).rgb+\n"
        "  texture(uImage,(base+vec2(1.0,3.0))*texel).rgb+texture(uImage,(base+vec2(3.0,3.0))*texel).rgb)*0.25;\n"
        " vec3 q=floor(c*255.0+0.5);float y=floor((66.0*q.r+129.0*q.g+25.0*q.b+128.0)/256.0)+16.0;\n"
        " color=vec4(y>uThreshold?q/255.0:vec3(0.0),1.0);\n}\n";
    // Tap sums never exceed one per draw, so only the EFB value clamps.
    const auto blur = [&](unsigned taps, std::array<int, 2> size) {
        return header + efb_size_glsl(efb) + "uniform float uWeight;\nuniform vec2 uOffsets[" + std::to_string(taps) +
               "];\nvoid main(){\n"
               " vec2 p=gl_FragCoord.xy/vec2(" +
               std::to_string(size[0]) + ".0," + std::to_string(size[1]) +
               ".0);vec3 s=vec3(0.0);\n"
               " for(int i=0;i<" +
               std::to_string(taps) +
               ";++i)s+=texture(uImage,p+uOffsets[i]).rgb;\n"
               " color=vec4(min(s*uWeight,vec3(1.0)),1.0);\n}\n";
    };
    const std::string add =
        header + size_glsl(efb.render_width, efb.render_height) +
        "uniform highp sampler2D uCoarse;\nuniform float uIntensity;\nvoid main(){\n"
        " vec2 p=gl_FragCoord.xy/uEfb;\n"
        " color=vec4(min((texture(uImage,p).rgb+texture(uCoarse,p).rgb)*uIntensity,vec3(1.0)),0.0);\n}\n";
    const std::string fragments[bloom_programs] = {mask, blur(12, sizes[1]), blur(36, sizes[2]), add};
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment = fragments[index];
    return pipeline;
}

GlesDrawPipeline alpha_fill_pipeline(FramebufferFetch fetch) {
    const bool arm = fetch == FramebufferFetch::arm;
    GlesDrawPipeline pipeline;
    pipeline.vertex = fullscreen_vertex;
    pipeline.fragment =
        std::string("#version 310 es\n#extension ") +
        (arm ? "GL_ARM_shader_framebuffer_fetch" : "GL_EXT_shader_framebuffer_fetch") +
        " : require\nprecision highp float;\nuniform vec4 uColor;\nuniform float uThreshold;\nlayout(location=0) " +
        (arm ? "out" : "inout") + " vec4 color;\nvoid main(){\n if(" + (arm ? "gl_LastFragColorARM" : "color") +
        ".a<uThreshold)discard;\n color=uColor;\n}\n";
    return pipeline;
}
}

GLuint InternalShaders::link(Internal kind, std::uint32_t mode, std::uint32_t count) const {
    const auto program = pipeline(kind, mode, count);
    auto* cached = direct_.load(std::memory_order_acquire);
    return cached ? cached->link_internal({internal_program_word, std::uint32_t(kind), mode, count}, program.vertex,
                                          program.fragment)
                  : link_pipeline(program);
}

std::optional<GlesInternalPrograms::Sources> InternalShaders::sources(const std::vector<std::uint32_t>& words) const {
    if (words.size() != 4 || words[0] != internal_program_word || words[1] < std::uint32_t(Internal::resident_copy) ||
        words[1] > std::uint32_t(Internal::alpha_fill))
        return std::nullopt;
    const auto kind = Internal(words[1]);
    if (kind > Internal::strip_tiles) {
        const auto modes = kind == Internal::bloom ? bloom_programs : kind == Internal::efb_pack ? 2u : 1u;
        if (words[2] >= modes || words[3] || (kind == Internal::alpha_fill && gpu_.fetch == FramebufferFetch::none))
            return std::nullopt;
        auto p = pipeline(kind, words[2], 0);
        return GlesInternalPrograms::Sources{std::move(p.vertex), std::move(p.fragment)};
    }
    const auto copy = CopyRules::copy_of_mode(words[2]);
    const auto limit = kind == Internal::strip_tiles  ? 0
                       : kind == Internal::strip_copy ? gpu_.draw_targets
                                                      : unsigned(merged_targets);
    const bool fast_format =
        copy.format == 1 || copy.format == 4 || copy.format == 6 || (copy.format >= 7 && copy.format <= 10);
    if (words[3] > limit || (limit && !words[3]) || copy.format > 12 ||
        ((words[2] & CopyRules::copy_mode_fast) && !fast_format))
        return std::nullopt;
    auto p = pipeline(kind, words[2], words[3]);
    return GlesInternalPrograms::Sources{std::move(p.vertex), std::move(p.fragment)};
}

GlesDrawPipeline InternalShaders::pipeline(Internal kind, std::uint32_t mode, std::uint32_t count) const {
    switch (kind) {
    case Internal::resident_copy: return resident_pipeline(efb_, mode, count);
    case Internal::strip_copy: return strip_pipeline(mode, count);
    case Internal::strip_tiles: return tiles_pipeline();
    case Internal::display_copy: return display_copy_pipeline(efb_);
    case Internal::display_present: return display_present_pipeline(efb_);
    case Internal::rgb_copy_taps: return rgb_copy_taps_pipeline(efb_);
    case Internal::rgb_copy: return rgb_copy_pipeline(efb_);
    case Internal::rgb_present: return rgb_present_pipeline(efb_);
    case Internal::clear: return clear_pipeline(efb_);
    case Internal::efb_format: return efb_format_pipeline();
    case Internal::tile_pack: return tile_pack_pipeline();
    case Internal::efb_pack: return efb_pack_pipeline(mode != 0);
    case Internal::bloom: return bloom_pipeline(efb_, mode);
    case Internal::alpha_fill: return alpha_fill_pipeline(gpu_.fetch);
    }
    throw std::logic_error("unknown internal program");
}
}
