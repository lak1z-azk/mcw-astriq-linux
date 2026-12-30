#pragma once
#include "vulkan_readback.h"
#include "foveate_nv12_spv.h"
#include "vendor/ffnvcodec/dynlink_loader.h"
#include <array>
#include <iostream>

// Independent Vulkan/CUDA/NVENC interop implementation. Pixel data stays in
// device-local memory; only the two compressed H264 access units reach the CPU.
class GpuEncoder {
    VulkanReadback &vk;
    CudaFunctions *cu = nullptr;
    NvencFunctions *library = nullptr;
    CUcontext cuda{};
    CUexternalMemory external{};
    CUdeviceptr cudaPixels{};
    NV_ENCODE_API_FUNCTION_LIST api{};
    struct Eye {
        void *session{};
        NV_ENC_REGISTERED_PTR registered{};
        NV_ENC_OUTPUT_PTR output{};
        NV_ENC_INPUT_PTR mapped{};
    };
    Eye eyes[2];
    VkBuffer pixels{};
    VkDeviceMemory memory{};
    VkDeviceSize allocation{};
    VkShaderModule shader{};
    VkSampler sampler{};
    VkDescriptorSetLayout descriptors{};
    VkDescriptorPool descriptorPool{};
    VkDescriptorSet set{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline pipeline{};
    std::map<uint64_t, VkImageView> views;
    uint32_t width, height, pitch, eyeBytes, fps;
    uint64_t frames = 0;
    bool forceIdr = true;
    void cudaCheck(CUresult result, const char *action) {
        if (result != CUDA_SUCCESS) {
            const char *text = nullptr;
            if (cu)
                cu->cuGetErrorString(result, &text);
            throw std::runtime_error(std::string(action) + ": " + (text ? text : "CUDA error"));
        }
    }
    void encodeCheck(NVENCSTATUS result, const char *action) {
        if (result != NV_ENC_SUCCESS)
            throw std::runtime_error(std::string(action) + ": NVENC " + std::to_string(result));
    }
    VkImageView imageView(uint64_t handle) {
        if (views.count(handle))
            return views.at(handle);
        auto &image = vk.images.at(handle);
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = image.image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = (image.format == VK_FORMAT_B8G8R8A8_SRGB || image.format == VK_FORMAT_B8G8R8A8_UNORM)
                          ? VK_FORMAT_B8G8R8A8_UNORM
                          : VK_FORMAT_R8G8B8A8_UNORM;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view{};
        vkcheck(vkCreateImageView(vk.device, &info, nullptr, &view), "create encoded-RGB source view");
        views.emplace(handle, view);
        return view;
    }

  public:
    double gpuMs = 0, encodeMs = 0;
    GpuEncoder(VulkanReadback &context, uint32_t codedWidth, uint32_t codedHeight, uint32_t rate)
        : vk(context), width(codedWidth), height(codedHeight), fps(rate) {
        if (width % 4 || height % 2 || width < 64 || height < 64 || rate < 30 || rate > 144)
            throw std::runtime_error("Unsupported GPU encoding dimensions/rate");
        try {
            pitch = (width + 255) & ~255u;
            eyeBytes = pitch * height * 3 / 2;
            VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
            ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.pNext = &ext;
            bi.size = uint64_t(eyeBytes) * 2;
            bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            vkcheck(vkCreateBuffer(vk.device, &bi, nullptr, &pixels), "create GPU NV12 buffer");
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(vk.device, pixels, &req);
            allocation = req.size;
            VkExportMemoryAllocateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
            exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
            dedicated.buffer = pixels;
            dedicated.pNext = &exportInfo;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.pNext = &dedicated;
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = vk.memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkcheck(vkAllocateMemory(vk.device, &ai, nullptr, &memory), "allocate GPU NV12 memory");
            vkcheck(vkBindBufferMemory(vk.device, pixels, memory, 0), "bind GPU NV12 memory");
            VkDescriptorSetLayoutBinding bindings[3] = {
                {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
            VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            dl.bindingCount = 3;
            dl.pBindings = bindings;
            vkcheck(vkCreateDescriptorSetLayout(vk.device, &dl, nullptr, &descriptors),
                    "create GPU descriptors");
            VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
            VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dp.maxSets = 1;
            dp.poolSizeCount = 2;
            dp.pPoolSizes = sizes;
            vkcheck(vkCreateDescriptorPool(vk.device, &dp, nullptr, &descriptorPool),
                    "create GPU descriptor pool");
            VkDescriptorSetAllocateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ds.descriptorPool = descriptorPool;
            ds.descriptorSetCount = 1;
            ds.pSetLayouts = &descriptors;
            vkcheck(vkAllocateDescriptorSets(vk.device, &ds, &set), "allocate GPU descriptors");
            VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = 1;
            pl.pSetLayouts = &descriptors;
            pl.pushConstantRangeCount = 1;
            pl.pPushConstantRanges = &range;
            vkcheck(vkCreatePipelineLayout(vk.device, &pl, nullptr, &pipelineLayout),
                    "create GPU pipeline layout");
            VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            sm.codeSize = sizeof(foveate_nv12_spv);
            sm.pCode = foveate_nv12_spv;
            vkcheck(vkCreateShaderModule(vk.device, &sm, nullptr, &shader), "create GPU foveation shader");
            VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cp.layout = pipelineLayout;
            cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp.stage.module = shader;
            cp.stage.pName = "main";
            vkcheck(vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &cp, nullptr, &pipeline),
                    "create GPU foveation pipeline");
            VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            si.magFilter = si.minFilter = VK_FILTER_LINEAR;
            si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            si.maxLod = 0;
            vkcheck(vkCreateSampler(vk.device, &si, nullptr, &sampler), "create GPU source sampler");
            if (cuda_load_functions(&cu, nullptr) || nvenc_load_functions(&library, nullptr))
                throw std::runtime_error("CUDA/NVENC libraries unavailable");
            cudaCheck(cu->cuInit(0), "initialize CUDA");
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            props.pNext = &id;
            vkGetPhysicalDeviceProperties2(vk.physical, &props);
            int devices = 0;
            cudaCheck(cu->cuDeviceGetCount(&devices), "enumerate CUDA devices");
            int chosen = -1;
            for (int i = 0; i < devices; i++) {
                CUuuid uuid{};
                if (cu->cuDeviceGetUuid && cu->cuDeviceGetUuid(&uuid, i) == CUDA_SUCCESS &&
                    std::memcmp(uuid.bytes, id.deviceUUID, 16) == 0) {
                    chosen = i;
                    break;
                }
            }
            if (chosen < 0)
                throw std::runtime_error("No CUDA device matches Vulkan UUID");
            cudaCheck(cu->cuCtxCreate(&cuda, 0, chosen), "create matching CUDA context");
            auto getFd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(vk.device, "vkGetMemoryFdKHR");
            VkMemoryGetFdInfoKHR fi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
            fi.memory = memory;
            fi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            int fd = -1;
            vkcheck(getFd(vk.device, &fi, &fd), "export GPU NV12 memory");
            CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
            desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
            desc.handle.fd = fd;
            desc.size = allocation;
            desc.flags = 1u /* CUDA external dedicated allocation */;
            auto imported = cu->cuImportExternalMemory(&external, &desc);
            if (imported != CUDA_SUCCESS)
                close(fd);
            cudaCheck(imported, "import NV12 memory into CUDA");
            CUDA_EXTERNAL_MEMORY_BUFFER_DESC map{};
            map.size = uint64_t(eyeBytes) * 2;
            cudaCheck(cu->cuExternalMemoryGetMappedBuffer(&cudaPixels, external, &map),
                      "map GPU NV12 buffer");
            api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
            encodeCheck(library->NvEncodeAPICreateInstance(&api), "load NVENC API");
            for (int e = 0; e < 2; e++) {
                auto &eye = eyes[e];
                NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
                open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
                open.device = cuda;
                open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
                open.apiVersion = NVENCAPI_VERSION;
                encodeCheck(api.nvEncOpenEncodeSessionEx(&open, &eye.session), "open NVENC eye");
                NV_ENC_PRESET_CONFIG preset{};
                preset.version = NV_ENC_PRESET_CONFIG_VER;
                preset.presetCfg.version = NV_ENC_CONFIG_VER;
                encodeCheck(api.nvEncGetEncodePresetConfigEx(eye.session, NV_ENC_CODEC_H264_GUID,
                                                             NV_ENC_PRESET_P1_GUID,
                                                             NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset),
                            "get low-latency NVENC preset");
                auto config = preset.presetCfg;
                config.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
                config.gopLength = fps;
                config.frameIntervalP = 1;
                config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
                config.rcParams.averageBitRate = 40'000'000;
                config.rcParams.maxBitRate = 40'000'000;
                config.rcParams.vbvBufferSize = 40'000'000 / fps;
                config.rcParams.vbvInitialDelay = config.rcParams.vbvBufferSize;
                config.rcParams.enableLookahead = 0;
                config.rcParams.enableAQ = 0;
                config.rcParams.enableTemporalAQ = 0;
                config.rcParams.zeroReorderDelay = 1;
                config.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
                auto &h264 = config.encodeCodecConfig.h264Config;
                h264.repeatSPSPPS = 1;
                h264.outputAUD = 0;
                h264.idrPeriod = fps;
                h264.h264VUIParameters.videoSignalTypePresentFlag = 1;
                h264.h264VUIParameters.videoFullRangeFlag = 1;
                h264.h264VUIParameters.colourDescriptionPresentFlag = 1;
                h264.h264VUIParameters.colourPrimaries = static_cast<NV_ENC_VUI_COLOR_PRIMARIES>(1);
                h264.h264VUIParameters.transferCharacteristics =
                    static_cast<NV_ENC_VUI_TRANSFER_CHARACTERISTIC>(1);
                h264.h264VUIParameters.colourMatrix = static_cast<NV_ENC_VUI_MATRIX_COEFFS>(1);
                NV_ENC_INITIALIZE_PARAMS init{};
                init.version = NV_ENC_INITIALIZE_PARAMS_VER;
                init.encodeGUID = NV_ENC_CODEC_H264_GUID;
                init.presetGUID = NV_ENC_PRESET_P1_GUID;
                init.encodeWidth = init.darWidth = width;
                init.encodeHeight = init.darHeight = height;
                init.frameRateNum = fps;
                init.frameRateDen = 1;
                init.enablePTD = 1;
                init.encodeConfig = &config;
                init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
                encodeCheck(api.nvEncInitializeEncoder(eye.session, &init), "initialize NVENC eye");
                NV_ENC_CREATE_BITSTREAM_BUFFER output{};
                output.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
                encodeCheck(api.nvEncCreateBitstreamBuffer(eye.session, &output), "create NVENC output");
                eye.output = output.bitstreamBuffer;
                NV_ENC_REGISTER_RESOURCE input{};
                input.version = NV_ENC_REGISTER_RESOURCE_VER;
                input.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
                input.width = width;
                input.height = height;
                input.pitch = pitch;
                input.resourceToRegister = reinterpret_cast<void *>(cudaPixels + uint64_t(e) * eyeBytes);
                input.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
                input.bufferUsage = NV_ENC_INPUT_IMAGE;
                encodeCheck(api.nvEncRegisterResource(eye.session, &input), "register GPU NV12 eye");
                eye.registered = input.registeredResource;
            }
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~GpuEncoder() { cleanup(); }
    void forceNextIdr() { forceIdr = true; }
    std::array<std::vector<uint8_t>, 2> encode(uint64_t handles[2], const float bounds[2][4],
                                               uint32_t rawWidth, uint32_t rawHeight,
                                               const float *fov = nullptr, const float *renderQ = nullptr) {
        for (int e = 0; e < 2; e++)
            VulkanReadback::waitWriter(vk.images.at(handles[e]).syncfd);
        auto begin = std::chrono::steady_clock::now();
        VkDescriptorImageInfo image[2];
        VkWriteDescriptorSet writes[3]{};
        for (int e = 0; e < 2; e++) {
            for (int i = 0; i < 4; i++)
                if (!std::isfinite(bounds[e][i]) || bounds[e][i] < 0 || bounds[e][i] > 1)
                    throw std::runtime_error("Invalid GPU source bounds");
            image[e] = {sampler, imageView(handles[e]), VK_IMAGE_LAYOUT_GENERAL};
            writes[e] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[e].dstSet = set;
            writes[e].dstBinding = e;
            writes[e].descriptorCount = 1;
            writes[e].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[e].pImageInfo = &image[e];
        }
        VkDescriptorBufferInfo buffer{pixels, 0, uint64_t(eyeBytes) * 2};
        writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[2].dstSet = set;
        writes[2].dstBinding = 2;
        writes[2].descriptorCount = 1;
        writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[2].pBufferInfo = &buffer;
        vkUpdateDescriptorSets(vk.device, 3, writes, 0, nullptr);
        vkcheck(vkResetCommandBuffer(vk.command, 0), "reset GPU encode command");
        VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkcheck(vkBeginCommandBuffer(vk.command, &cb), "begin GPU preprocessing");
        vkCmdBindPipeline(vk.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(vk.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0,
                                nullptr);
        // 1 = head-locked projection grid, 2 = world-locked sky sphere (diagnostics only)
        // Live tuning (diagnostics): <logs>/vr-tuning.txt = "pattern B C linear", re-read every 0.5 s.
        // pattern 0 off / 1 head-locked grid / 2 world-locked sky; B,C = foveation curve; linear 1 = no
        // foveation.
        static int testPattern =
            getenv("VDSTREAMER_VR_TEST_PATTERN") ? std::atoi(getenv("VDSTREAMER_VR_TEST_PATTERN")) : 0;
        static bool linear =
            getenv("VDSTREAMER_VR_FOVEATION") && std::string(getenv("VDSTREAMER_VR_FOVEATION")) == "0";
        static float curveB = .25f, curveC = .125f;
        static auto nextTune = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() >= nextTune) {
            nextTune = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            auto dir = bridge_directory();
            FILE *tf = fopen((dir.substr(0, dir.rfind('/')) + "/logs/vr-tuning.txt").c_str(), "r");
            if (tf) {
                int pat = 0, lin = 0;
                float b = .25f, c = .125f;
                if (fscanf(tf, "%d %f %f %d", &pat, &b, &c, &lin) >= 3 && b > .01f && b < .49f && c > .01f &&
                    c < .49f) {
                    if (pat != testPattern || b != curveB || c != curveC || bool(lin) != linear)
                        std::cout << "VR tuning: pattern " << pat << " B " << b << " C " << c << " linear "
                                  << lin << std::endl;
                    testPattern = pat;
                    curveB = b;
                    curveC = c;
                    linear = lin != 0;
                }
                fclose(tf);
            }
        }
        struct Push {
            int32_t sizes[4], layout[4];
            float bounds[2][4], fov[8], q[4], curve[4];
        } push{{int32_t(width), int32_t(height), int32_t(rawWidth), int32_t(rawHeight)},
               {int32_t(pitch), int32_t(eyeBytes), fov && renderQ ? testPattern : 0, linear ? 1 : 0},
               {},
               {},
               {0, 0, 0, 1},
               {curveB, curveC, 0, 0}};
        if (fov)
            std::memcpy(push.fov, fov, sizeof(push.fov));
        if (renderQ)
            std::memcpy(push.q, renderQ, sizeof(push.q));
        std::memcpy(push.bounds, bounds, sizeof(push.bounds));
        vkCmdPushConstants(vk.command, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(vk.command, (width / 4 + 7) / 8, (height / 2 + 7) / 8, 2);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        vkCmdPipelineBarrier(vk.command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        vkcheck(vkEndCommandBuffer(vk.command), "end GPU preprocessing");
        vkcheck(vkResetFences(vk.device, 1, &vk.fence), "reset GPU encode fence");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &vk.command;
        vkcheck(vkQueueSubmit(vk.queue, 1, &submit, vk.fence), "submit GPU preprocessing");
        vkcheck(vkWaitForFences(vk.device, 1, &vk.fence, VK_TRUE, 1'000'000'000), "wait GPU preprocessing");
        auto ready = std::chrono::steady_clock::now();
        gpuMs = std::chrono::duration<double, std::milli>(ready - begin).count();
        // IDR every second (1.5.10 behaviour, proven decodable on the stock client) plus on client
        // ForceKeyFrame. A 10 s period left the headset showing solid-colour garbage after any lost
        // reference.
        for (auto &eye : eyes) {
            NV_ENC_MAP_INPUT_RESOURCE map{};
            map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
            map.registeredResource = eye.registered;
            encodeCheck(api.nvEncMapInputResource(eye.session, &map), "map NVENC input");
            eye.mapped = map.mappedResource;
            NV_ENC_PIC_PARAMS pic{};
            pic.version = NV_ENC_PIC_PARAMS_VER;
            pic.inputBuffer = eye.mapped;
            pic.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
            pic.inputWidth = width;
            pic.inputHeight = height;
            pic.inputPitch = pitch;
            pic.outputBitstream = eye.output;
            pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            pic.inputTimeStamp = frames;
            pic.frameIdx = uint32_t(frames);
            if (forceIdr || frames % fps == 0)
                pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
            encodeCheck(api.nvEncEncodePicture(eye.session, &pic), "encode GPU eye");
        }
        std::array<std::vector<uint8_t>, 2> result;
        for (int e = 0; e < 2; e++) {
            auto &eye = eyes[e];
            NV_ENC_LOCK_BITSTREAM output{};
            output.version = NV_ENC_LOCK_BITSTREAM_VER;
            output.outputBitstream = eye.output;
            encodeCheck(api.nvEncLockBitstream(eye.session, &output), "read encoded eye");
            auto data = static_cast<uint8_t *>(output.bitstreamBufferPtr);
            result[e].assign(data, data + output.bitstreamSizeInBytes);
            encodeCheck(api.nvEncUnlockBitstream(eye.session, eye.output), "unlock encoded eye");
            encodeCheck(api.nvEncUnmapInputResource(eye.session, eye.mapped), "unmap encoded eye");
            eye.mapped = nullptr;
        }
        frames++;
        forceIdr = false;
        encodeMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ready).count();
        return result;
    }
    void cleanup() {

        for (auto &eye : eyes)
            if (eye.session) {
                if (eye.mapped)
                    api.nvEncUnmapInputResource(eye.session, eye.mapped);
                if (eye.registered)
                    api.nvEncUnregisterResource(eye.session, eye.registered);
                if (eye.output)
                    api.nvEncDestroyBitstreamBuffer(eye.session, eye.output);
                api.nvEncDestroyEncoder(eye.session);
                eye = {};
            }
        if (cudaPixels && cu)
            cu->cuMemFree(cudaPixels);
        cudaPixels = 0;
        if (external && cu)
            cu->cuDestroyExternalMemory(external);
        external = nullptr;
        if (cuda && cu)
            cu->cuCtxDestroy(cuda);
        cuda = nullptr;
        if (cu)
            cuda_free_functions(&cu);
        if (library)
            nvenc_free_functions(&library);
        if (vk.device) {
            vkDeviceWaitIdle(vk.device);
            for (auto &[h, view] : views)
                vkDestroyImageView(vk.device, view, nullptr);
            views.clear();
            if (pipeline)
                vkDestroyPipeline(vk.device, pipeline, nullptr);
            if (pipelineLayout)
                vkDestroyPipelineLayout(vk.device, pipelineLayout, nullptr);
            if (descriptorPool)
                vkDestroyDescriptorPool(vk.device, descriptorPool, nullptr);
            if (descriptors)
                vkDestroyDescriptorSetLayout(vk.device, descriptors, nullptr);
            if (shader)
                vkDestroyShaderModule(vk.device, shader, nullptr);
            if (sampler)
                vkDestroySampler(vk.device, sampler, nullptr);
            if (pixels)
                vkDestroyBuffer(vk.device, pixels, nullptr);
            if (memory)
                vkFreeMemory(vk.device, memory, nullptr);
        }
    }
};
