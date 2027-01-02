#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/fb.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <vulkan/vulkan.h>

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s){ (void)s; g_stop = 1; }
static void die(const char *m){ fprintf(stderr,"ERR: %s\n",m); exit(1); }
static void dvk(VkResult r,const char*m){ if(r!=VK_SUCCESS){ fprintf(stderr,"ERR %s: %d\n",m,r); exit(1);} }

static uint32_t find_mem(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags flags){
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd,&mp);
    for(uint32_t i=0;i<mp.memoryTypeCount;i++)
        if((bits&(1u<<i)) && (mp.memoryTypes[i].propertyFlags&flags)==flags) return i;
    for(uint32_t i=0;i<mp.memoryTypeCount;i++) if((bits&(1u<<i))) return i;
    die("no mem"); return 0;
}

static const char *pick_shader(const char *env_name, const char *tmp_path, const char *persist_path){
    const char *e = getenv(env_name);
    if(e && e[0] && access(e, R_OK)==0) return e;
    if(access(tmp_path, R_OK)==0) return tmp_path;
    if(access(persist_path, R_OK)==0) return persist_path;
    /* return env if set (so error message shows it), else tmp path */
    if(e && e[0]) return e;
    return tmp_path;
}

static VkShaderModule load_shader(VkDevice dev, const char*path){
    FILE*f=fopen(path,"rb");
    if(!f){ fprintf(stderr,"shader open failed: %s: %s\n", path, strerror(errno)); exit(1); }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    if(n <= 0){ fclose(f); fprintf(stderr,"shader empty: %s\n", path); exit(1); }
    uint32_t *buf=(uint32_t*)malloc(((size_t)n+3)&~(size_t)3);
    if(!buf){ fclose(f); die("oom shader"); }
    memset(buf,0,((size_t)n+3)&~(size_t)3);
    if(fread(buf,1,(size_t)n,f) != (size_t)n){ fclose(f); die("shader read"); }
    fclose(f);
    VkShaderModuleCreateInfo ci={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,.codeSize=(size_t)n,.pCode=buf};
    VkShaderModule sm; dvk(vkCreateShaderModule(dev,&ci,NULL,&sm),"shader"); free(buf); return sm;
}

static void mat4_identity(float*m){ memset(m,0,16*sizeof(float)); m[0]=m[5]=m[10]=m[15]=1; }
static void mat4_mul(float*out,const float*a,const float*b){
    float r[16]; memset(r,0,sizeof(r));
    for(int c=0;c<4;c++) for(int rr=0;rr<4;rr++) for(int k=0;k<4;k++) r[c*4+rr]+=a[k*4+rr]*b[c*4+k];
    memcpy(out,r,sizeof(r));
}
static void mat4_perspective(float*m,float fovy,float aspect,float zn,float zf){
    memset(m,0,16*sizeof(float));
    float f=1.f/tanf(fovy*0.5f);
    m[0]=f/aspect; m[5]=-f; /* flip Y for Vulkan */
    m[10]=zf/(zn-zf); m[11]=-1; m[14]=(zf*zn)/(zn-zf);
}
static void mat4_translate(float*m,float x,float y,float z){ mat4_identity(m); m[12]=x; m[13]=y; m[14]=z; }
static void mat4_rotate(float*m,float ax,float ay,float az,float angle){
    float c=cosf(angle), s=sinf(angle), t=1-c; float l=sqrtf(ax*ax+ay*ay+az*az); if(l==0) l=1; ax/=l;ay/=l;az/=l;
    mat4_identity(m);
    m[0]=t*ax*ax+c;    m[1]=t*ax*ay+az*s; m[2]=t*ax*az-ay*s;
    m[4]=t*ax*ay-az*s; m[5]=t*ay*ay+c;    m[6]=t*ay*az+ax*s;
    m[8]=t*ax*az+ay*s; m[9]=t*ay*az-ax*s; m[10]=t*az*az+c;
}

typedef struct { float pos[3]; float color[3]; } Vertex;
static const Vertex cube_verts[] = {
    {{-1,-1, 1},{1,0,0}}, {{ 1,-1, 1},{1,0,0}}, {{ 1, 1, 1},{1,0,0}}, {{-1,-1, 1},{1,0,0}}, {{ 1, 1, 1},{1,0,0}}, {{-1, 1, 1},{1,0,0}},
    {{ 1,-1,-1},{0,1,0}}, {{-1,-1,-1},{0,1,0}}, {{-1, 1,-1},{0,1,0}}, {{ 1,-1,-1},{0,1,0}}, {{-1, 1,-1},{0,1,0}}, {{ 1, 1,-1},{0,1,0}},
    {{-1, 1, 1},{0,0,1}}, {{ 1, 1, 1},{0,0,1}}, {{ 1, 1,-1},{0,0,1}}, {{-1, 1, 1},{0,0,1}}, {{ 1, 1,-1},{0,0,1}}, {{-1, 1,-1},{0,0,1}},
    {{-1,-1,-1},{1,1,0}}, {{ 1,-1,-1},{1,1,0}}, {{ 1,-1, 1},{1,1,0}}, {{-1,-1,-1},{1,1,0}}, {{ 1,-1, 1},{1,1,0}}, {{-1,-1, 1},{1,1,0}},
    {{ 1,-1, 1},{1,0,1}}, {{ 1,-1,-1},{1,0,1}}, {{ 1, 1,-1},{1,0,1}}, {{ 1,-1, 1},{1,0,1}}, {{ 1, 1,-1},{1,0,1}}, {{ 1, 1, 1},{1,0,1}},
    {{-1,-1,-1},{0,1,1}}, {{-1,-1, 1},{0,1,1}}, {{-1, 1, 1},{0,1,1}}, {{-1,-1,-1},{0,1,1}}, {{-1, 1, 1},{0,1,1}}, {{-1, 1,-1},{0,1,1}},
};

static void usage(const char *argv0){
    fprintf(stderr,
        "Usage: %s [WIDTH HEIGHT [FRAMES]] [--frames N] [--size WxH]\n"
        "  WIDTH HEIGHT   render size (default 480 480; 0 means auto from fb)\n"
        "  FRAMES         frame count, 0 = run forever (default 0)\n"
        "  --frames N     frame count (overrides positional)\n"
        "  --size WxH     render size (overrides positional)\n"
        "Env:\n"
        "  CUBE_VERT      path to cube.vert.spv (fallback: /tmp then /root/persist)\n"
        "  CUBE_FRAG      path to cube.frag.spv (fallback: /tmp then /root/persist)\n"
        "  FB_DEV         framebuffer device (default /dev/fb0)\n", argv0);
}

static int parse_int(const char *s, int def){
    if(!s || !*s) return def;
    char *e=NULL; long v=strtol(s,&e,10);
    if(e==s || *e) return def;
    return (int)v;
}

int main(int argc,char**argv){
    int W = 480;
    int H = 480;
    int frames = 0; /* 0 = forever */
    int frames_set = 0;
    int size_set = 0;

    /* positional args first (backward compat): W H frames */
    int pos[3]; int npos=0;
    for(int i=1;i<argc;i++){
        if(strcmp(argv[i],"--help")==0 || strcmp(argv[i],"-h")==0){ usage(argv[0]); return 0; }
        else if(strcmp(argv[i],"--frames")==0 && i+1<argc){ frames=parse_int(argv[++i],0); frames_set=1; }
        else if(strncmp(argv[i],"--frames=",9)==0){ frames=parse_int(argv[i]+9,0); frames_set=1; }
        else if(strcmp(argv[i],"--size")==0 && i+1<argc){
            int sw=0,sh=0; if(sscanf(argv[++i], "%dx%d", &sw,&sh)==2){ W=sw; H=sh; size_set=1; }
            else { fprintf(stderr,"bad --size: %s\n", argv[i]); return 1; }
        }
        else if(strncmp(argv[i],"--size=",7)==0){
            int sw=0,sh=0; if(sscanf(argv[i]+7, "%dx%d", &sw,&sh)==2){ W=sw; H=sh; size_set=1; }
            else { fprintf(stderr,"bad --size: %s\n", argv[i]+7); return 1; }
        }
        else if(argv[i][0]=='-'){ fprintf(stderr,"unknown arg: %s\n", argv[i]); usage(argv[0]); return 1; }
        else if(npos < 3){ pos[npos++]=parse_int(argv[i], -1); }
        else { fprintf(stderr,"too many args: %s\n", argv[i]); usage(argv[0]); return 1; }
    }
    if(!size_set && npos >= 1 && pos[0] >= 0) W = pos[0];
    if(!size_set && npos >= 2 && pos[1] >= 0) H = pos[1];
    if(!frames_set && npos >= 3 && pos[2] >= 0) frames = pos[2];

    if(W < 0) W = 0;
    if(H < 0) H = 0;

    struct sigaction sa; memset(&sa,0,sizeof(sa)); sa.sa_handler=on_sig; sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,&sa,NULL); sigaction(SIGTERM,&sa,NULL);

    const char *fbdev = getenv("FB_DEV");
    if(!fbdev || !*fbdev) fbdev = "/dev/fb0";
    int fb_fd = open(fbdev, O_RDWR);
    struct fb_var_screeninfo vinfo; struct fb_fix_screeninfo finfo;
    uint8_t *fb=NULL; int fb_w=0, fb_h=0, fb_bpp=4, fb_stride=0; size_t fb_size=0;
    if(fb_fd>=0){
        if(ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo)==0 && ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo)==0){
            fb_w=vinfo.xres; fb_h=vinfo.yres; fb_bpp=vinfo.bits_per_pixel/8; fb_stride=finfo.line_length;
            fb_size = finfo.smem_len ? finfo.smem_len : (size_t)fb_stride*fb_h;
            fb = (uint8_t*)mmap(NULL, fb_size, PROT_READ|PROT_WRITE, MAP_SHARED, fb_fd, 0);
            if(fb==MAP_FAILED){ perror("mmap fb"); fb=NULL; }
            else fprintf(stderr,"fb %s %dx%d bpp=%d stride=%d size=%zu\n",fbdev,fb_w,fb_h,fb_bpp*8,fb_stride,fb_size);
        } else {
            perror("fb ioctl");
        }
    } else {
        fprintf(stderr,"fb open %s failed: %s (continuing without display)\n", fbdev, strerror(errno));
    }

    /* Auto-size: if 0, pick a centered square that fits the fb nicely. */
    if(W == 0 || H == 0){
        if(fb_w > 0 && fb_h > 0){
            int side = fb_w < fb_h ? fb_w : fb_h;
            /* keep it reasonable and aligned */
            if(side > 720) side = 720;
            if(W == 0) W = side;
            if(H == 0) H = side;
        } else {
            if(W == 0) W = 480;
            if(H == 0) H = 480;
        }
    }
    if(W < 16) W = 16;
    if(H < 16) H = 16;

    const char *vert_path = pick_shader("CUBE_VERT", "/tmp/cube.vert.spv", "/root/persist/cube.vert.spv");
    const char *frag_path = pick_shader("CUBE_FRAG", "/tmp/cube.frag.spv", "/root/persist/cube.frag.spv");
    fprintf(stderr,"shaders: vert=%s frag=%s\n", vert_path, frag_path);

    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_1,.pApplicationName="vkcube_fb"};
    VkInstanceCreateInfo ici={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance inst; dvk(vkCreateInstance(&ici,NULL,&inst),"inst");
    uint32_t n=1; VkPhysicalDevice pd; VkResult er = vkEnumeratePhysicalDevices(inst,&n,&pd);
    if(er!=VK_SUCCESS || n==0){ fprintf(stderr,"ERR enum pd: %d count=%u\n", er, n); return 1; }
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd,&props);
    fprintf(stderr,"gpu: %s\n", props.deviceName);
    uint32_t qfc=0; vkGetPhysicalDeviceQueueFamilyProperties(pd,&qfc,NULL);
    VkQueueFamilyProperties *qfp=(VkQueueFamilyProperties*)calloc(qfc,sizeof(*qfp));
    if(!qfp) die("oom qfp");
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&qfc,qfp);
    uint32_t qf=UINT32_MAX; for(uint32_t i=0;i<qfc;i++) if(qfp[i].queueFlags&VK_QUEUE_GRAPHICS_BIT){qf=i;break;} free(qfp);
    if(qf==UINT32_MAX) die("no gfx queue");
    float prio=1.0f; VkDeviceQueueCreateInfo qci={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=qf,.queueCount=1,.pQueuePriorities=&prio};
    VkDeviceCreateInfo dci={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qci};
    VkDevice dev; dvk(vkCreateDevice(pd,&dci,NULL,&dev),"dev");
    VkQueue queue; vkGetDeviceQueue(dev,qf,0,&queue);

    VkImageCreateInfo imgci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=VK_FORMAT_R8G8B8A8_UNORM,
        .extent={(uint32_t)W,(uint32_t)H,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,
        .usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage img; dvk(vkCreateImage(dev,&imgci,NULL,&img),"img");
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev,img,&mr);
    VkMemoryAllocateInfo mai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=find_mem(pd,mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory imgMem; dvk(vkAllocateMemory(dev,&mai,NULL,&imgMem),"imgMem"); vkBindImageMemory(dev,img,imgMem,0);
    VkImageViewCreateInfo ivci={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=img,.viewType=VK_IMAGE_VIEW_TYPE_2D,.format=VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    VkImageView iv; dvk(vkCreateImageView(dev,&ivci,NULL,&iv),"iv");

    VkImageCreateInfo dimgci=imgci; dimgci.format=VK_FORMAT_D16_UNORM; dimgci.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkImage dimg; dvk(vkCreateImage(dev,&dimgci,NULL,&dimg),"dimg");
    vkGetImageMemoryRequirements(dev,dimg,&mr);
    mai.allocationSize=mr.size; mai.memoryTypeIndex=find_mem(pd,mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory dimgMem; dvk(vkAllocateMemory(dev,&mai,NULL,&dimgMem),"dimgMem"); vkBindImageMemory(dev,dimg,dimgMem,0);
    VkImageViewCreateInfo divci=ivci; divci.image=dimg; divci.format=VK_FORMAT_D16_UNORM; divci.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    VkImageView diview; dvk(vkCreateImageView(dev,&divci,NULL,&diview),"div");

    VkAttachmentDescription atts[2]; memset(atts,0,sizeof(atts));
    atts[0].format=VK_FORMAT_R8G8B8A8_UNORM; atts[0].samples=VK_SAMPLE_COUNT_1_BIT; atts[0].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; atts[0].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    atts[0].initialLayout=VK_IMAGE_LAYOUT_UNDEFINED; atts[0].finalLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    atts[1].format=VK_FORMAT_D16_UNORM; atts[1].samples=VK_SAMPLE_COUNT_1_BIT; atts[1].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; atts[1].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].initialLayout=VK_IMAGE_LAYOUT_UNDEFINED; atts[1].finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cref={0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference dref={1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub={.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS,.colorAttachmentCount=1,.pColorAttachments=&cref,.pDepthStencilAttachment=&dref};
    VkSubpassDependency deps[2];
    memset(deps,0,sizeof(deps));
    /* External -> 0: acquire attachments for rendering. */
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = 0;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    /* 0 -> External: make color attachment readable by transfer/copy. */
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,.attachmentCount=2,.pAttachments=atts,.subpassCount=1,.pSubpasses=&sub,.dependencyCount=2,.pDependencies=deps};
    VkRenderPass rp; dvk(vkCreateRenderPass(dev,&rpci,NULL,&rp),"rp");
    VkImageView views2[2]={iv,diview};
    VkFramebufferCreateInfo fbci={.sType=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,.renderPass=rp,.attachmentCount=2,.pAttachments=views2,.width=(uint32_t)W,.height=(uint32_t)H,.layers=1};
    VkFramebuffer framebuffer; dvk(vkCreateFramebuffer(dev,&fbci,NULL,&framebuffer),"fb");
    /* vertex buffer */
    VkBufferCreateInfo bci={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=sizeof(cube_verts),.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    VkBuffer vb; dvk(vkCreateBuffer(dev,&bci,NULL,&vb),"vb");
    vkGetBufferMemoryRequirements(dev,vb,&mr);
    mai.allocationSize=mr.size; mai.memoryTypeIndex=find_mem(pd,mr.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory vbMem; dvk(vkAllocateMemory(dev,&mai,NULL,&vbMem),"vbMem"); vkBindBufferMemory(dev,vb,vbMem,0);
    void*mp; vkMapMemory(dev,vbMem,0,sizeof(cube_verts),0,&mp); memcpy(mp,cube_verts,sizeof(cube_verts)); vkUnmapMemory(dev,vbMem);

    /* readback image (linear) */
    VkImageCreateInfo rimgci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=VK_FORMAT_R8G8B8A8_UNORM,
        .extent={(uint32_t)W,(uint32_t)H,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_LINEAR,
        .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage rimg; dvk(vkCreateImage(dev,&rimgci,NULL,&rimg),"rimg");
    vkGetImageMemoryRequirements(dev,rimg,&mr);
    VkMemoryAllocateInfo rmai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=find_mem(pd,mr.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory rimgMem; dvk(vkAllocateMemory(dev,&rmai,NULL,&rimgMem),"rimgMem"); vkBindImageMemory(dev,rimg,rimgMem,0);
    void*rmap; dvk(vkMapMemory(dev,rimgMem,0,VK_WHOLE_SIZE,0,&rmap),"map rimg");
    VkImageSubresource subres={VK_IMAGE_ASPECT_COLOR_BIT,0,0}; VkSubresourceLayout rlayout; vkGetImageSubresourceLayout(dev,rimg,&subres,&rlayout);

    /* pipeline */
    VkShaderModule vs = load_shader(dev, vert_path);
    VkShaderModule fs = load_shader(dev, frag_path);
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_VERTEX_BIT,.module=vs,.pName="main"},
        {.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_FRAGMENT_BIT,.module=fs,.pName="main"},
    };
    VkVertexInputBindingDescription bind={0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[2]={{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},{1,0,VK_FORMAT_R32G32B32_SFLOAT,12}};
    VkPipelineVertexInputStateCreateInfo vi={.sType=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,.vertexBindingDescriptionCount=1,.pVertexBindingDescriptions=&bind,.vertexAttributeDescriptionCount=2,.pVertexAttributeDescriptions=attrs};
    VkPipelineInputAssemblyStateCreateInfo ia={.sType=VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp={0,0,(float)W,(float)H,0,1};
    VkRect2D sc={{0,0},{(uint32_t)W,(uint32_t)H}};
    VkPipelineViewportStateCreateInfo vpst={.sType=VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,.viewportCount=1,.pViewports=&vp,.scissorCount=1,.pScissors=&sc};
    VkPipelineRasterizationStateCreateInfo rs={.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,.polygonMode=VK_POLYGON_MODE_FILL,.cullMode=VK_CULL_MODE_BACK_BIT,.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE,.lineWidth=1.0f};
    VkPipelineMultisampleStateCreateInfo ms={.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dsci={.sType=VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,.depthTestEnable=VK_TRUE,.depthWriteEnable=VK_TRUE,.depthCompareOp=VK_COMPARE_OP_LESS};
    VkPipelineColorBlendAttachmentState cba={.colorWriteMask=0xF};
    VkPipelineColorBlendStateCreateInfo cb={.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,.attachmentCount=1,.pAttachments=&cba};
    VkPushConstantRange pcr={VK_SHADER_STAGE_VERTEX_BIT,0,64};
    VkPipelineLayoutCreateInfo plci={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,.pushConstantRangeCount=1,.pPushConstantRanges=&pcr};
    VkPipelineLayout pl; dvk(vkCreatePipelineLayout(dev,&plci,NULL,&pl),"pl");
    VkGraphicsPipelineCreateInfo gpci={.sType=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,.stageCount=2,.pStages=stages,.pVertexInputState=&vi,.pInputAssemblyState=&ia,.pViewportState=&vpst,.pRasterizationState=&rs,.pMultisampleState=&ms,.pDepthStencilState=&dsci,.pColorBlendState=&cb,.layout=pl,.renderPass=rp,.subpass=0};
    VkPipeline pipe; dvk(vkCreateGraphicsPipelines(dev,VK_NULL_HANDLE,1,&gpci,NULL,&pipe),"pipe");

    VkCommandPoolCreateInfo cpci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=qf};
    VkCommandPool pool; dvk(vkCreateCommandPool(dev,&cpci,NULL,&pool),"pool");
    VkCommandBufferAllocateInfo cbai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    VkCommandBuffer cmd; dvk(vkAllocateCommandBuffers(dev,&cbai,&cmd),"cmd");
    VkFenceCreateInfo fci={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence; dvk(vkCreateFence(dev,&fci,NULL,&fence),"fence");
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    /* clear fb once so centered cube has clean borders */
    if(fb && fb_size > 0 && (W < fb_w || H < fb_h)){
        memset(fb, 0, fb_size);
    }

    int frame=0;
    fprintf(stderr,"starting render loop (%dx%d), frames=%d\n", W,H,frames);
    while(!g_stop && (frames==0 || frame < frames)){
        struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
        float t = (now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec)*1e-9f;
        float angle = t * 1.2f;

        float proj[16], view[16], model[16], mv[16], mvp[16], rot1[16], rot2[16];
        mat4_perspective(proj, 45.f * (float)M_PI / 180.f, (float)W/(float)H, 0.1f, 100.f);
        mat4_translate(view, 0, 0, -5.0f);
        mat4_rotate(rot1, 1, 0, 0, angle * 0.7f);
        mat4_rotate(rot2, 0, 1, 0, angle);
        mat4_mul(model, rot2, rot1);
        mat4_mul(mv, view, model);
        mat4_mul(mvp, proj, mv);

        dvk(vkResetFences(dev,1,&fence),"reset fence");
        dvk(vkResetCommandBuffer(cmd,0),"reset cmd");
        VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        dvk(vkBeginCommandBuffer(cmd,&bi),"begin");
        VkClearValue cvs[2]; memset(cvs,0,sizeof(cvs));
        cvs[0].color.float32[0]=0.05f; cvs[0].color.float32[1]=0.05f; cvs[0].color.float32[2]=0.08f; cvs[0].color.float32[3]=1.0f;
        cvs[1].depthStencil.depth=1.0f; cvs[1].depthStencil.stencil=0;
        VkRenderPassBeginInfo rpbi={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,.renderPass=rp,.framebuffer=framebuffer,.renderArea={{0,0},{(uint32_t)W,(uint32_t)H}},.clearValueCount=2,.pClearValues=cvs};
        vkCmdBeginRenderPass(cmd,&rpbi,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
        VkDeviceSize off=0; vkCmdBindVertexBuffers(cmd,0,1,&vb,&off);
        vkCmdPushConstants(cmd,pl,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(mvp),mvp);
        vkCmdDraw(cmd,36,1,0,0);
        vkCmdEndRenderPass(cmd);

        /* barrier + copy to linear readback */
        VkImageMemoryBarrier bar={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        bar.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; bar.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        bar.image=rimg; bar.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; bar.subresourceRange.levelCount=1; bar.subresourceRange.layerCount=1;
        bar.srcAccessMask=0; bar.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        bar.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED; bar.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&bar);
        VkImageCopy copy={0};
        copy.srcSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; copy.srcSubresource.layerCount=1;
        copy.dstSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; copy.dstSubresource.layerCount=1;
        copy.extent.width=(uint32_t)W; copy.extent.height=(uint32_t)H; copy.extent.depth=1;
        vkCmdCopyImage(cmd,img,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,rimg,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
        VkImageMemoryBarrier bar2=bar;
        bar2.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; bar2.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        bar2.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; bar2.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,NULL,0,NULL,1,&bar2);
        dvk(vkEndCommandBuffer(cmd),"end");

        VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
        VkResult sr = vkQueueSubmit(queue,1,&si,fence);
        if(sr != VK_SUCCESS){
            fprintf(stderr,"WARN: vkQueueSubmit frame %d -> %d (stopping GPU submits, keeping last frame)\n", frame+1, (int)sr);
            if(frame == 0){
                goto gpu_done_failed;
            }
            for(int hold=frame; !g_stop && (frames==0 || hold < frames); hold++){
                if(fb && fb_bpp > 0){
                    int ox = (fb_w - W)/2;
                    int oy = (fb_h - H)/2;
                    int src_x0 = 0, dst_x0 = ox;
                    int src_y0 = 0, dst_y0 = oy;
                    if(dst_x0 < 0){ src_x0 = -dst_x0; dst_x0 = 0; }
                    if(dst_y0 < 0){ src_y0 = -dst_y0; dst_y0 = 0; }
                    int copy_w = W - src_x0;
                    int copy_h = H - src_y0;
                    if(dst_x0 + copy_w > fb_w) copy_w = fb_w - dst_x0;
                    if(dst_y0 + copy_h > fb_h) copy_h = fb_h - dst_y0;
                    if(copy_w > 0 && copy_h > 0){
                        for(int y=0;y<copy_h;y++){
                            uint8_t *src = (uint8_t*)rmap + rlayout.offset + (size_t)(src_y0 + y)*rlayout.rowPitch + (size_t)src_x0*4;
                            uint8_t *dst = fb + (size_t)(dst_y0 + y)*fb_stride + (size_t)dst_x0*fb_bpp;
                            if(fb_bpp==4){ for(int x=0;x<copy_w;x++){ dst[x*4+0]=src[x*4+2]; dst[x*4+1]=src[x*4+1]; dst[x*4+2]=src[x*4+0]; dst[x*4+3]=255; } }
                            else if(fb_bpp==3){ for(int x=0;x<copy_w;x++){ dst[x*3+0]=src[x*4+2]; dst[x*3+1]=src[x*4+1]; dst[x*3+2]=src[x*4+0]; } }
                            else if(fb_bpp==2){ for(int x=0;x<copy_w;x++){ uint16_t r=src[x*4+0]>>3,g=src[x*4+1]>>2,b=src[x*4+2]>>3; ((uint16_t*)dst)[x]=(uint16_t)((r<<11)|(g<<5)|b);} }
                        }
                    }
                }
                frame = hold+1;
                if(frame % 60 == 0) fprintf(stderr, "display-only frame %d\n", frame);
                usleep(16666);
            }
            break;
        }
        VkResult wr = vkWaitForFences(dev,1,&fence,VK_TRUE,10000000000ULL);
        if(wr != VK_SUCCESS){ fprintf(stderr,"WARN: wait frame %d -> %d\n", frame+1, (int)wr); break; }

        /* copy to fb (center; crop if render larger than fb) */
        if(fb && fb_bpp > 0){
            int ox = (fb_w - W)/2;
            int oy = (fb_h - H)/2;
            int src_x0 = 0, dst_x0 = ox;
            int src_y0 = 0, dst_y0 = oy;
            if(dst_x0 < 0){ src_x0 = -dst_x0; dst_x0 = 0; }
            if(dst_y0 < 0){ src_y0 = -dst_y0; dst_y0 = 0; }
            int copy_w = W - src_x0;
            int copy_h = H - src_y0;
            if(dst_x0 + copy_w > fb_w) copy_w = fb_w - dst_x0;
            if(dst_y0 + copy_h > fb_h) copy_h = fb_h - dst_y0;
            if(copy_w > 0 && copy_h > 0){
                for(int y=0;y<copy_h;y++){
                    uint8_t *src = (uint8_t*)rmap + rlayout.offset + (size_t)(src_y0 + y)*rlayout.rowPitch + (size_t)src_x0*4;
                    uint8_t *dst = fb + (size_t)(dst_y0 + y)*fb_stride + (size_t)dst_x0*fb_bpp;
                    if(fb_bpp==4){
                        /* RGBA -> BGRA/XRGB */
                        for(int x=0;x<copy_w;x++){
                            dst[x*4+0]=src[x*4+2];
                            dst[x*4+1]=src[x*4+1];
                            dst[x*4+2]=src[x*4+0];
                            dst[x*4+3]=255;
                        }
                    } else if(fb_bpp==3){
                        for(int x=0;x<copy_w;x++){
                            dst[x*3+0]=src[x*4+2];
                            dst[x*3+1]=src[x*4+1];
                            dst[x*3+2]=src[x*4+0];
                        }
                    } else if(fb_bpp==2){
                        for(int x=0;x<copy_w;x++){
                            uint16_t r=src[x*4+0]>>3, g=src[x*4+1]>>2, b=src[x*4+2]>>3;
                            ((uint16_t*)dst)[x]=(uint16_t)((r<<11)|(g<<5)|b);
                        }
                    } else {
                        /* fallback: copy min bytes */
                        size_t nbytes = (size_t)copy_w * 4;
                        size_t dst_avail = (size_t)copy_w * (size_t)fb_bpp;
                        memcpy(dst, src, nbytes < dst_avail ? nbytes : dst_avail);
                    }
                }
            }
        }

        frame++;
        if(frame % 60 == 0){
            struct timespec t2; clock_gettime(CLOCK_MONOTONIC,&t2);
            double elapsed = (t2.tv_sec-t0.tv_sec) + (t2.tv_nsec-t0.tv_nsec)*1e-9;
            if(elapsed > 0) fprintf(stderr,"frame %d elapsed=%.2fs fps=%.2f\n", frame, elapsed, frame/elapsed);
        }
    }
    fprintf(stderr,"done frames=%d\n", frame);

gpu_done_failed:
    if(fb && fb != MAP_FAILED) munmap(fb, fb_size);
    if(fb_fd>=0) close(fb_fd);

    /* best-effort cleanup (process exit will reclaim anyway) */
    if(frame > 0) vkDeviceWaitIdle(dev);
    vkDestroyFence(dev,fence,NULL);
    vkDestroyCommandPool(dev,pool,NULL);
    vkDestroyPipeline(dev,pipe,NULL);
    vkDestroyPipelineLayout(dev,pl,NULL);
    vkDestroyShaderModule(dev,fs,NULL);
    vkDestroyShaderModule(dev,vs,NULL);
    vkDestroyFramebuffer(dev,framebuffer,NULL);
    vkDestroyRenderPass(dev,rp,NULL);
    vkDestroyImageView(dev,diview,NULL);
    vkDestroyImage(dev,dimg,NULL);
    vkFreeMemory(dev,dimgMem,NULL);
    vkDestroyImageView(dev,iv,NULL);
    vkDestroyImage(dev,img,NULL);
    vkFreeMemory(dev,imgMem,NULL);
    vkUnmapMemory(dev,rimgMem);
    vkDestroyImage(dev,rimg,NULL);
    vkFreeMemory(dev,rimgMem,NULL);
    vkDestroyBuffer(dev,vb,NULL);
    vkFreeMemory(dev,vbMem,NULL);
    vkDestroyDevice(dev,NULL);
    vkDestroyInstance(inst,NULL);
    return 0;
}
