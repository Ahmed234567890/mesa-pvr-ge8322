#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>
static void die(VkResult r,const char*what){ if(r){ fprintf(stderr,"%s: %d\n",what,(int)r); exit(1);} }
int main(int argc,char**argv){
  int frames = argc>1?atoi(argv[1]):2;
  uint32_t n=0; vkEnumerateInstanceExtensionProperties(NULL,&n,NULL);
  VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_0};
  VkInstanceCreateInfo ici={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
  VkInstance inst; die(vkCreateInstance(&ici,NULL,&inst),"vkCreateInstance");
  uint32_t pc=0; vkEnumeratePhysicalDevices(inst,&pc,NULL); if(!pc){fprintf(stderr,"no physdev\n"); return 2;}
  VkPhysicalDevice phys[4]; pc=pc>4?4:pc; vkEnumeratePhysicalDevices(inst,&pc,phys);
  VkPhysicalDevice pd=phys[0];
  uint32_t qfc=0; vkGetPhysicalDeviceQueueFamilyProperties(pd,&qfc,NULL);
  VkQueueFamilyProperties qfp[16]; qfc=qfc>16?16:qfc; vkGetPhysicalDeviceQueueFamilyProperties(pd,&qfc,qfp);
  uint32_t qfi=UINT32_MAX; for(uint32_t i=0;i<qfc;i++) if(qfp[i].queueFlags&VK_QUEUE_GRAPHICS_BIT){qfi=i;break;}
  if(qfi==UINT32_MAX){fprintf(stderr,"no gfx queue\n"); return 3;}
  float prio=1.0f; VkDeviceQueueCreateInfo qci={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=qfi,.queueCount=1,.pQueuePriorities=&prio};
  VkDeviceCreateInfo dci={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qci};
  VkDevice dev; die(vkCreateDevice(pd,&dci,NULL,&dev),"vkCreateDevice");
  VkQueue q; vkGetDeviceQueue(dev,qfi,0,&q);
  VkImageCreateInfo im={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=VK_FORMAT_R8G8B8A8_UNORM,.extent={64,64,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED};
  VkImage img; die(vkCreateImage(dev,&im,NULL,&img),"vkCreateImage");
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev,img,&mr);
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd,&mp);
  uint32_t mt=UINT32_MAX; for(uint32_t i=0;i<mp.memoryTypeCount;i++) if((mr.memoryTypeBits&(1u<<i)) && (mp.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)){mt=i;break;}
  if(mt==UINT32_MAX) for(uint32_t i=0;i<mp.memoryTypeCount;i++) if(mr.memoryTypeBits&(1u<<i)){mt=i;break;}
  VkMemoryAllocateInfo mai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=mt};
  VkDeviceMemory mem; die(vkAllocateMemory(dev,&mai,NULL,&mem),"alloc"); die(vkBindImageMemory(dev,img,mem,0),"bind");
  VkImageViewCreateInfo iv={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=img,.viewType=VK_IMAGE_VIEW_TYPE_2D,.format=VK_FORMAT_R8G8B8A8_UNORM,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
  VkImageView view; die(vkCreateImageView(dev,&iv,NULL,&view),"view");
  VkAttachmentDescription att={.format=VK_FORMAT_R8G8B8A8_UNORM,.samples=VK_SAMPLE_COUNT_1_BIT,.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR,.storeOp=VK_ATTACHMENT_STORE_OP_STORE,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED,.finalLayout=VK_IMAGE_LAYOUT_GENERAL};
  VkAttachmentReference ref={0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub={.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS,.colorAttachmentCount=1,.pColorAttachments=&ref};
  VkRenderPassCreateInfo rpci={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,.attachmentCount=1,.pAttachments=&att,.subpassCount=1,.pSubpasses=&sub};
  VkRenderPass rp; die(vkCreateRenderPass(dev,&rpci,NULL,&rp),"rp");
  VkFramebufferCreateInfo fbci={.sType=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,.renderPass=rp,.attachmentCount=1,.pAttachments=&view,.width=64,.height=64,.layers=1};
  VkFramebuffer fb; die(vkCreateFramebuffer(dev,&fbci,NULL,&fb),"fb");
  VkCommandPoolCreateInfo cpci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=qfi};
  VkCommandPool pool; die(vkCreateCommandPool(dev,&cpci,NULL,&pool),"pool");
  VkCommandBufferAllocateInfo cbai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
  VkCommandBuffer cmd; die(vkAllocateCommandBuffers(dev,&cbai,&cmd),"cb");
  for(int f=0; f<frames; f++){
    VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    die(vkBeginCommandBuffer(cmd,&bi),"begin");
    VkClearValue cv; cv.color.float32[0]=1.0f; cv.color.float32[1]=0.0f; cv.color.float32[2]=f?1.0f:0.0f; cv.color.float32[3]=1.0f;
    VkRenderPassBeginInfo rbi={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,.renderPass=rp,.framebuffer=fb,.renderArea={{0,0},{64,64}},.clearValueCount=1,.pClearValues=&cv};
    vkCmdBeginRenderPass(cmd,&rbi,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cmd);
    die(vkEndCommandBuffer(cmd),"end");
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
    VkFenceCreateInfo fci={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence; die(vkCreateFence(dev,&fci,NULL,&fence),"fence");
    VkResult r = vkQueueSubmit(q,1,&si,fence);
    fprintf(stderr,"frame %d submit: %d\n", f, (int)r);
    if(r!=VK_SUCCESS){ fprintf(stderr,"frame %d submit failed\n", f); return 10+f; }
    r = vkWaitForFences(dev,1,&fence,VK_TRUE,10000000000ULL);
    fprintf(stderr,"frame %d wait: %d\n", f, (int)r);
    vkDestroyFence(dev,fence,NULL);
    vkResetCommandBuffer(cmd,0);
    if(r!=VK_SUCCESS){ fprintf(stderr,"frame %d wait failed\n", f); return 20+f; }
  }
  fprintf(stderr,"ALL %d frames OK\n", frames);
  vkDeviceWaitIdle(dev);
  return 0;
}
