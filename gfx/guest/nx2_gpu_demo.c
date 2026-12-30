/* SPDX-License-Identifier: GPL-2.0-or-later
 * nx2-gpu-demo - standalone Linux Vulkan graphics demo verifying the
 * NX2Linux GPU acceleration bridge (libvulkan.so.1 -> libvulkan_nx2.so ->
 * nx2_hostcall -> OunceVK NVIDIA T239 on Switch 2 / SimVK in Sandbox).
 *
 * Renders N 1280x720 frames with SPIR-V vertex/fragment shaders into a
 * VkImage, copies the final frame into a host-visible VkBuffer, verifies
 * non-black multi-color output, reports GPU name + FPS + frame time, and
 * optionally saves a PPM proof image.
 *
 * Usage: nx2-gpu-demo [frames] [out.ppm]
 *        nx2-gpu-demo --probe enumerate|device|image|buffer
 * Probe stages stop before the next operation and never submit any work.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "nx2_gpu_demo_spv.h"

#include "nx2_vk_policy.h"
#include "../../host/include/nx2hw.h"
#include "../../diag/include/nx2prof.h"

enum probe_stage { RENDER, ENUMERATE, DEVICE, IMAGE, BUFFER };
static enum probe_stage probe;
static int trace_render;

static void checkpoint(const char *operation)
{
	if (probe == RENDER && !trace_render)
		return;
	printf("nx2-gpu-demo: probe %s\n", operation);
	fflush(stdout);
	syscall(NX2_SYS_PROF_CTL, (long)NX2_PROF_OP_MARK, "vulkan_probe", operation);
}

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

#define VK_CHECK(expr, msg) do { \
	checkpoint(msg); \
	VkResult _r = (expr); \
	if (_r != VK_SUCCESS) { \
		fprintf(stderr, "nx2-gpu-demo: FAIL %s (VkResult=%d)\n", msg, (int)_r); \
		goto cleanup; \
	} \
} while (0)

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
		if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want)
			return i;
	return UINT32_MAX;
}

int main(int argc, char **argv)
{
	int result = 1;
	VkInstance inst = VK_NULL_HANDLE;
	VkDevice dev = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	VkImage img = VK_NULL_HANDLE;
	VkDeviceMemory im_mem = VK_NULL_HANDLE;
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory buf_mem = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	VkRenderPass rp = VK_NULL_HANDLE;
	VkFramebuffer fb = VK_NULL_HANDLE;
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkPipelineLayout pl = VK_NULL_HANDLE;
	VkPipeline pipe = VK_NULL_HANDLE;
	VkCommandPool cpool = VK_NULL_HANDLE;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkFence fence = VK_NULL_HANDLE;
	if (argc > 1 && (!*argv[1] || strspn(argv[1], "0123456789") != strlen(argv[1]))) {
		if (argc == 3 && !strcmp(argv[1], "--probe")) {
			if (!strcmp(argv[2], "enumerate")) probe = ENUMERATE;
			if (!strcmp(argv[2], "device")) probe = DEVICE;
			if (!strcmp(argv[2], "image")) probe = IMAGE;
			if (!strcmp(argv[2], "buffer")) probe = BUFFER;
		}
		if (!probe) {
			fprintf(stderr, "usage: nx2-gpu-demo [frames [out.ppm]] | --probe enumerate|device|image|buffer\n");
			return 2;
		}
	}
	int frames = !probe && argc > 1 ? atoi(argv[1]) : 60;
	if (frames < 1) frames = 1;
	const char *out_ppm = !probe && argc > 2 ? argv[2] : NULL;
	const uint32_t W = 1280, H = 720;

	struct nx2_gpu_info gi;
	memset(&gi, 0, sizeof(gi));
	/* Include the first submit and teardown in short diagnostic runs. */
	trace_render = !probe && frames <= 3;
	if (syscall(NX2_SYS_GPU_INFO, &gi) != 0 || !(gi.flags & NX2_GPU_FLAG_VULKAN)) {
		fprintf(stderr, "nx2-gpu-demo: SKIP guest Vulkan unavailable\n");
		return 77;
	}
	int allowed = nx2_vk_devices_allowed(gi.flags);
	printf("nx2-gpu-demo: device_policy=%s\n", allowed ? "enabled" : "enumeration-only");
	if (!allowed && probe != ENUMERATE) {
		fprintf(stderr, "nx2-gpu-demo: SKIP guest Vulkan device disabled\n");
		return 77;
	}
	printf("nx2-gpu-demo: host-bridge backend=%s vulkan_icd=%u device=\"%s\" driver=\"%s\"\n",
	       gi.backend, (gi.flags >> 1) & 1u, gi.device_name, gi.driver_info);

	uint32_t api_ver = VK_API_VERSION_1_0;
	VK_CHECK(vkEnumerateInstanceVersion(&api_ver), "vkEnumerateInstanceVersion");
	printf("nx2-gpu-demo: loader Vulkan API %u.%u.%u\n",
	       VK_VERSION_MAJOR(api_ver), VK_VERSION_MINOR(api_ver), VK_VERSION_PATCH(api_ver));

	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = "NX2Linux GPU Demo",
		.applicationVersion = VK_MAKE_VERSION(0, 6, 1),
		.pEngineName = "NX2PC",
		.engineVersion = VK_MAKE_VERSION(0, 6, 1),
		.apiVersion = VK_API_VERSION_1_1,
	};
	VkInstanceCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &app,
	};
	VK_CHECK(vkCreateInstance(&ici, NULL, &inst), "vkCreateInstance");

	uint32_t pd_cnt = 0;
	VK_CHECK(vkEnumeratePhysicalDevices(inst, &pd_cnt, NULL), "vkEnumeratePhysicalDevices(count)");
	if (pd_cnt == 0) {
		fprintf(stderr, "nx2-gpu-demo: FAIL no Vulkan physical devices\n");
		goto cleanup;
	}
	VkPhysicalDevice pds[8];
	if (pd_cnt > 8) pd_cnt = 8;
	VK_CHECK(vkEnumeratePhysicalDevices(inst, &pd_cnt, pds), "vkEnumeratePhysicalDevices(list)");
	VkPhysicalDevice pd = pds[0];

	VkPhysicalDeviceProperties props;
	checkpoint("vkGetPhysicalDeviceProperties");
	vkGetPhysicalDeviceProperties(pd, &props);
	printf("nx2-gpu-demo: VkPhysicalDevice=\"%s\" vendor=0x%04x device=0x%04x type=%u api=%u.%u.%u\n",
	       props.deviceName, props.vendorID, props.deviceID, props.deviceType,
	       VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));

	uint32_t qf_cnt = 0;
	checkpoint("vkGetPhysicalDeviceQueueFamilyProperties");
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_cnt, NULL);
	VkQueueFamilyProperties qfs[8];
	if (qf_cnt > 8) qf_cnt = 8;
	checkpoint("vkGetPhysicalDeviceQueueFamilyProperties");
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_cnt, qfs);
	uint32_t gfx_qf = UINT32_MAX;
	for (uint32_t i = 0; i < qf_cnt; i++) {
		if (qfs[i].queueCount && (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) { gfx_qf = i; break; }
	}

	if (gfx_qf == UINT32_MAX) {
		fprintf(stderr, "nx2-gpu-demo: no graphics queue\n");
		goto cleanup;
	}
	if (probe == ENUMERATE) {
		result = 0;
		goto cleanup;
	}
	float qprio = 1.0f;
	VkDeviceQueueCreateInfo qci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = gfx_qf,
		.queueCount = 1,
		.pQueuePriorities = &qprio,
	};
	VkDeviceCreateInfo dci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.queueCreateInfoCount = 1,
		.pQueueCreateInfos = &qci,
	};
	VK_CHECK(vkCreateDevice(pd, &dci, NULL, &dev), "vkCreateDevice");
	checkpoint("vkGetDeviceQueue");
	vkGetDeviceQueue(dev, gfx_qf, 0, &queue);
	if (!queue) {
		fprintf(stderr, "nx2-gpu-demo: FAIL missing graphics queue\n");
		goto cleanup;
	}

	VkPhysicalDeviceMemoryProperties mp;
	checkpoint("vkGetPhysicalDeviceMemoryProperties");
	vkGetPhysicalDeviceMemoryProperties(pd, &mp);

	if (probe == DEVICE) {
		result = 0;
		goto cleanup;
	}
	/* Offscreen 1280x720 color image */
	VkImageCreateInfo imci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.extent = { W, H, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	VK_CHECK(vkCreateImage(dev, &imci, NULL, &img), "vkCreateImage");
	VkMemoryRequirements im_req;
	checkpoint("vkGetImageMemoryRequirements");
	vkGetImageMemoryRequirements(dev, img, &im_req);
	VkMemoryAllocateInfo im_ai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = im_req.size,
		.memoryTypeIndex = find_mem_type(&mp, im_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
	};
	if (im_ai.memoryTypeIndex == UINT32_MAX) {
		fprintf(stderr, "nx2-gpu-demo: no device-local memory type\n");
		goto cleanup;
	}
	VK_CHECK(vkAllocateMemory(dev, &im_ai, NULL, &im_mem), "vkAllocateMemory(image)");
	VK_CHECK(vkBindImageMemory(dev, img, im_mem, 0), "vkBindImageMemory");

	if (probe == IMAGE) {
		result = 0;
		goto cleanup;
	}
	/* Readback staging buffer */
	VkDeviceSize fb_bytes = (VkDeviceSize)W * H * 4ULL;
	VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = fb_bytes,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VK_CHECK(vkCreateBuffer(dev, &bci, NULL, &buf), "vkCreateBuffer");
	VkMemoryRequirements buf_req;
	checkpoint("vkGetBufferMemoryRequirements");
	vkGetBufferMemoryRequirements(dev, buf, &buf_req);
	VkMemoryAllocateInfo buf_ai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = buf_req.size,
		.memoryTypeIndex = find_mem_type(&mp, buf_req.memoryTypeBits,
						 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
	};
	if (buf_ai.memoryTypeIndex == UINT32_MAX) {
		fprintf(stderr, "nx2-gpu-demo: no coherent host-readable memory type\n");
		goto cleanup;
	}
	VK_CHECK(vkAllocateMemory(dev, &buf_ai, NULL, &buf_mem), "vkAllocateMemory(buffer)");
	VK_CHECK(vkBindBufferMemory(dev, buf, buf_mem, 0), "vkBindBufferMemory");

	if (probe == BUFFER) {
		result = 0;
		goto cleanup;
	}
	VkImageViewCreateInfo ivci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = img,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	VK_CHECK(vkCreateImageView(dev, &ivci, NULL, &view), "vkCreateImageView");

	VkAttachmentDescription att = {
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	};
	VkAttachmentReference att_ref = { .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1,
		.pColorAttachments = &att_ref,
	};
	VkSubpassDependency transfer = {
		.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
		.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
	};
	VkRenderPassCreateInfo rpci = {
		.dependencyCount = 1, .pDependencies = &transfer,
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments = &att,
		.subpassCount = 1,
		.pSubpasses = &sub,
	};
	VK_CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp), "vkCreateRenderPass");

	VkFramebufferCreateInfo fbci = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
		.renderPass = rp,
		.attachmentCount = 1,
		.pAttachments = &view,
		.width = W,
		.height = H,
		.layers = 1,
	};
	VK_CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb), "vkCreateFramebuffer");

	/* SPIR-V shaders + Graphics pipeline */
	VkShaderModuleCreateInfo vsci = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = sizeof(nx2_demo_vert_spv),
		.pCode = nx2_demo_vert_spv,
	};
	VkShaderModuleCreateInfo fsci = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = sizeof(nx2_demo_frag_spv),
		.pCode = nx2_demo_frag_spv,
	};
	VK_CHECK(vkCreateShaderModule(dev, &vsci, NULL, &vs), "vkCreateShaderModule(vert)");
	VK_CHECK(vkCreateShaderModule(dev, &fsci, NULL, &fs), "vkCreateShaderModule(frag)");

	VkPipelineShaderStageCreateInfo stages[2] = {
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" },
	};
	VkPipelineVertexInputStateCreateInfo vis = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo ias = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	};
	VkViewport vp = { 0.f, 0.f, (float)W, (float)H, 0.f, 1.f };
	VkRect2D sc = { { 0, 0 }, { W, H } };
	VkPipelineViewportStateCreateInfo vps = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc,
	};
	VkPipelineRasterizationStateCreateInfo rs = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
		.frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.0f,
	};
	VkPipelineMultisampleStateCreateInfo ms = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};
	VkPipelineColorBlendAttachmentState cba = {
		.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
	};
	VkPipelineColorBlendStateCreateInfo cbs = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1, .pAttachments = &cba,
	};
	VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	VK_CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl), "vkCreatePipelineLayout");

	VkGraphicsPipelineCreateInfo gpci = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount = 2, .pStages = stages, .pVertexInputState = &vis,
		.pInputAssemblyState = &ias, .pViewportState = &vps, .pRasterizationState = &rs,
		.pMultisampleState = &ms, .pColorBlendState = &cbs, .layout = pl, .renderPass = rp,
	};
	VK_CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe), "vkCreateGraphicsPipelines");

	VkCommandPoolCreateInfo cpci = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
		.queueFamilyIndex = gfx_qf,
	};
	VK_CHECK(vkCreateCommandPool(dev, &cpci, NULL, &cpool), "vkCreateCommandPool");

	VkCommandBufferAllocateInfo cbai = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
	};
	VK_CHECK(vkAllocateCommandBuffers(dev, &cbai, &cmd), "vkAllocateCommandBuffers");

	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VK_CHECK(vkCreateFence(dev, &fci, NULL, &fence), "vkCreateFence");

	uint64_t t0 = mono_ns();
	for (int f = 0; f < frames; f++) {
		VK_CHECK(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
		VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		VK_CHECK(vkBeginCommandBuffer(cmd, &cbi), "vkBeginCommandBuffer");
		VkClearValue cv = { .color = { .float32 = { 0.06f, 0.08f + 0.002f * (f % 60), 0.14f, 1.0f } } };
		VkRenderPassBeginInfo rbi = {
			.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
			.renderPass = rp, .framebuffer = fb,
			.renderArea = { { 0, 0 }, { W, H } },
			.clearValueCount = 1, .pClearValues = &cv,
		};
		vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRenderPass(cmd);
		if (f == frames - 1) {
			VkBufferImageCopy bic = {
				.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
				.imageExtent = { W, H, 1 },
			};
			vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &bic);
			VkMemoryBarrier host_read = {
				.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
				.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
			};
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
					     0, 1, &host_read, 0, NULL, 0, NULL);
		}
		VK_CHECK(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

		VkSubmitInfo si = {
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
			.commandBufferCount = 1, .pCommandBuffers = &cmd,
		};
		VK_CHECK(vkResetFences(dev, 1, &fence), "vkResetFences");
		VK_CHECK(vkQueueSubmit(queue, 1, &si, fence), "vkQueueSubmit");
		VK_CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ULL), "vkWaitForFences");
	}
	uint64_t t1 = mono_ns();
	double elapsed = (double)(t1 - t0) / 1e9;
	double fps = frames / (elapsed > 1e-6 ? elapsed : 1e-6);

	/* Verify rendered pixels */
	void *mapped = NULL;
	VK_CHECK(vkMapMemory(dev, buf_mem, 0, fb_bytes, 0, &mapped), "vkMapMemory");
	const uint8_t *rgba = (const uint8_t *)mapped;
	uint32_t nonblack = 0, unique_samples = 0;
	uint32_t seen[32];
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			const uint8_t *p = rgba + ((size_t)y * W + x) * 4;
			uint32_t rgb = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
			if (rgb) nonblack++;
			if ((x & 15) == 0 && (y & 15) == 0 && unique_samples < 32) {
				uint32_t k = 0;
				while (k < unique_samples && seen[k] != rgb) k++;
				if (k == unique_samples) seen[unique_samples++] = rgb;
			}
		}
	}
	if (out_ppm) {
		FILE *fp = fopen(out_ppm, "wb");
		if (fp) {
			fprintf(fp, "P6\n%u %u\n255\n", W, H);
			for (size_t i = 0; i < (size_t)W * H; i++)
				fwrite(rgba + i * 4, 1, 3, fp);
			fclose(fp);
		}
	}
	vkUnmapMemory(dev, buf_mem);

	result = (nonblack > 100000 && unique_samples >= 4) ? 0 : 2;
	printf("nx2-gpu-demo: %s rendered %d frames (%ux%u) in %.3f s -> %.1f FPS (%.2f ms/frame) | nonblack=%u unique_colors=%u\n",
	       result ? "FAIL" : "OK", frames, W, H, elapsed, fps, (elapsed * 1000.0) / frames, nonblack, unique_samples);
	fflush(stdout);

cleanup:
	if (dev) {
		checkpoint("vkDeviceWaitIdle");
		VkResult idle = vkDeviceWaitIdle(dev);
		if (idle != VK_SUCCESS) {
			fprintf(stderr, "nx2-gpu-demo: FAIL vkDeviceWaitIdle (VkResult=%d)\n", (int)idle);
			result = 1;
		}
		if (fence) vkDestroyFence(dev, fence, NULL);
		if (cmd) vkFreeCommandBuffers(dev, cpool, 1, &cmd);
		if (cpool) vkDestroyCommandPool(dev, cpool, NULL);
		if (pipe) vkDestroyPipeline(dev, pipe, NULL);
		if (pl) vkDestroyPipelineLayout(dev, pl, NULL);
		if (fs) vkDestroyShaderModule(dev, fs, NULL);
		if (vs) vkDestroyShaderModule(dev, vs, NULL);
		if (fb) vkDestroyFramebuffer(dev, fb, NULL);
		if (rp) vkDestroyRenderPass(dev, rp, NULL);
		if (view) vkDestroyImageView(dev, view, NULL);
		if (buf) {
			checkpoint("vkDestroyBuffer(buf)");
			vkDestroyBuffer(dev, buf, NULL);
		}
		if (buf_mem) {
			checkpoint("vkFreeMemory(buf_mem)");
			vkFreeMemory(dev, buf_mem, NULL);
		}
		if (img) {
			checkpoint("vkDestroyImage(img)");
			vkDestroyImage(dev, img, NULL);
		}
		if (im_mem) {
			checkpoint("vkFreeMemory(im_mem)");
			vkFreeMemory(dev, im_mem, NULL);
		}
		checkpoint("vkDestroyDevice");
		vkDestroyDevice(dev, NULL);
	}
	if (inst) {
		checkpoint("vkDestroyInstance");
		vkDestroyInstance(inst, NULL);
	}

	checkpoint(result ? "failed" : "complete");
	return result;
}
