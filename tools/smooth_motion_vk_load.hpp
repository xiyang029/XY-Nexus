#pragma once
#include <vulkan/vulkan.h>
#include "smooth_motion_fixture.h"
#include <cstring>
#include <vector>
#include <stdexcept>

struct SmoothMotionVkLoad {
  VkDevice device=nullptr; VkBuffer buffer=VK_NULL_HANDLE; VkDeviceMemory memory=VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout=VK_NULL_HANDLE; VkDescriptorPool pool=VK_NULL_HANDLE; VkDescriptorSet set=VK_NULL_HANDLE;
  VkPipelineLayout layout=VK_NULL_HANDLE; VkPipeline pipeline=VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr proc=nullptr;
  template<class T> T Get(const char* name) const { auto f=reinterpret_cast<T>(proc(device,name)); if(!f) throw std::runtime_error(name); return f; }
  static void Check(VkResult r) { if(r!=VK_SUCCESS) throw std::runtime_error("Vulkan compute load "+std::to_string(r)); }
  void Initialize(VkDevice dev,VkPhysicalDevice physical,PFN_vkGetDeviceProcAddr gd,PFN_vkGetPhysicalDeviceMemoryProperties props) {
    device=dev; proc=gd;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size=65536*4; bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    Check(Get<PFN_vkCreateBuffer>("vkCreateBuffer")(device,&bi,nullptr,&buffer));
    VkMemoryRequirements req{}; Get<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device,buffer,&req);
    VkPhysicalDeviceMemoryProperties mp{}; props(physical,&mp); unsigned type=0;
    while(type<mp.memoryTypeCount && (!(req.memoryTypeBits&(1u<<type)) || !(mp.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))) ++type;
    if(type==mp.memoryTypeCount) throw std::runtime_error("no device local memory");
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=req.size; ai.memoryTypeIndex=type;
    Check(Get<PFN_vkAllocateMemory>("vkAllocateMemory")(device,&ai,nullptr,&memory));
    Check(Get<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device,buffer,memory,0));
    VkDescriptorSetLayoutBinding binding{0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; si.bindingCount=1; si.pBindings=&binding;
    Check(Get<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(device,&si,nullptr,&set_layout));
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT,0,4};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; li.setLayoutCount=1; li.pSetLayouts=&set_layout; li.pushConstantRangeCount=1; li.pPushConstantRanges=&pc;
    Check(Get<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(device,&li,nullptr,&layout));
    std::vector<uint32_t> words(sizeof(g_smooth_motion_fixture)/4); std::memcpy(words.data(),g_smooth_motion_fixture,sizeof(g_smooth_motion_fixture));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; mi.codeSize=sizeof(g_smooth_motion_fixture); mi.pCode=words.data(); VkShaderModule module;
    Check(Get<PFN_vkCreateShaderModule>("vkCreateShaderModule")(device,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.layout=layout; ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module=module; ci.stage.pName="main";
    Check(Get<PFN_vkCreateComputePipelines>("vkCreateComputePipelines")(device,VK_NULL_HANDLE,1,&ci,nullptr,&pipeline));
    Get<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(device,module,nullptr);
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1}; VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; pi.maxSets=1; pi.poolSizeCount=1; pi.pPoolSizes=&size;
    Check(Get<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(device,&pi,nullptr,&pool));
    VkDescriptorSetAllocateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; di.descriptorPool=pool; di.descriptorSetCount=1; di.pSetLayouts=&set_layout;
    Check(Get<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(device,&di,&set));
    VkDescriptorBufferInfo buffer_info{buffer,0,VK_WHOLE_SIZE}; VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet=set; write.dstBinding=0; write.descriptorCount=1; write.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; write.pBufferInfo=&buffer_info;
    Get<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(device,1,&write,0,nullptr);
  }
  void Record(VkCommandBuffer command,unsigned iterations) const {
    // The shared workload buffer has a write dependency across pipelined frames.
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
    Get<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    Get<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    Get<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets")(command,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
    Get<PFN_vkCmdPushConstants>("vkCmdPushConstants")(command,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,4,&iterations);
    Get<PFN_vkCmdDispatch>("vkCmdDispatch")(command,1024,1,1);
  }
  void Destroy() {
    if(!device) return;
    Get<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(device,pool,nullptr);
    Get<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device,pipeline,nullptr);
    Get<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(device,layout,nullptr);
    Get<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(device,set_layout,nullptr);
    Get<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device,buffer,nullptr); Get<PFN_vkFreeMemory>("vkFreeMemory")(device,memory,nullptr);
  }
};
