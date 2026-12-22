// SPDX-License-Identifier: GPL-2.0-only
// A pipeline for dynamic rendering whose fragment shader reads its colour attachment through its tile image
// (VK_EXT_shader_tile_image), as metal2vulkan reads [[color(0)]]: of format FMT (a VkFormat number; R8G8B8A8_UNORM) and
// SAMPLES samples (1; tile-image-ms.spv is read for more). Only creates the pipeline: the driver compiles the shader, which
// AGX_MESA_DEBUG=shaders prints, where build.sh looks for the read of the tile (ld_tile). "library" as argv[1] makes the
// fragment shader's pipeline library alone, which does not know the colour formats: the driver has to refuse it.
// fullscreen.spv and tile-image.spv are read from the current directory.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #x, r_); exit(1); } } while (0)

static VkShaderModule module(VkDevice d, const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); exit(1); }
	static char buf[65536];
	size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, (const uint32_t *)buf};
	VkShaderModule m;
	CK(vkCreateShaderModule(d, &ci, 0, &m));
	return m;
}

int main(int argc, char **argv)
{
	int library = argc > 1 && !strcmp(argv[1], "library");
	VkFormat format = getenv("FMT") ? (VkFormat)atoi(getenv("FMT")) : VK_FORMAT_R8G8B8A8_UNORM;
	int samples = getenv("SAMPLES") ? atoi(getenv("SAMPLES")) : 1;
	VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "tile-image", 1, 0, 0, VK_API_VERSION_1_3};
	VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app};
	VkInstance inst;
	CK(vkCreateInstance(&ici, 0, &inst));
	uint32_t n = 1;
	VkPhysicalDevice pd;
	CK(vkEnumeratePhysicalDevices(inst, &n, &pd));

	VkPhysicalDeviceShaderTileImagePropertiesEXT props = {
	    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_PROPERTIES_EXT};
	VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &props};
	vkGetPhysicalDeviceProperties2(pd, &p2);
	if (!props.shaderTileImageCoherentReadAccelerated) { fprintf(stderr, "no coherent tile image reads\n"); return 1; }

	float prio = 1;
	VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio};
	const char *ext[] = {VK_EXT_SHADER_TILE_IMAGE_EXTENSION_NAME, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
	    VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME};
	VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl = {
	    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, 0, VK_TRUE};
	VkPhysicalDeviceShaderTileImageFeaturesEXT tile = {
	    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_FEATURES_EXT, &gpl, VK_TRUE};
	VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &tile};
	v13.dynamicRendering = VK_TRUE;
	VkPhysicalDeviceFeatures features = {.sampleRateShading = VK_TRUE};
	VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v13, 0, 1, &q, 0, 0, 3, ext, &features};
	VkDevice d;
	CK(vkCreateDevice(pd, &dci, 0, &d));

	VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	VkPipelineLayout pl;
	CK(vkCreatePipelineLayout(d, &plci, 0, &pl));
	VkPipelineShaderStageCreateInfo st[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, module(d, "fullscreen.spv"), "main"},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
		module(d, samples > 1 ? "tile-image-ms.spv" : "tile-image.spv"), "main"}};
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0,
	    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
	VkViewport vp = {0, 0, 64, 64, 0, 1};
	VkRect2D sc = {{0, 0}, {64, 64}};
	VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, &vp, 1, &sc};
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.lineWidth = 1;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0,
	    (VkSampleCountFlagBits)samples};
	VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	VkPipelineColorBlendAttachmentState cba = {0};
	cba.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, 0, 0, 1, &cba};
	VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &format};
	VkGraphicsPipelineLibraryCreateInfoEXT lib = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, 0,
	    VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT};
	VkGraphicsPipelineCreateInfo gci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, 0,
	    &vps, &rs, &ms, &ds, &cb, 0, pl};
	if (library) {
		ri.colorAttachmentCount = 0;	/* no part of this library's state */
		ri.pNext = &lib;
		gci.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
		gci.stageCount = 1;
		gci.pStages = &st[1];
		gci.pVertexInputState = 0;
		gci.pInputAssemblyState = 0;
		gci.pColorBlendState = 0;
	}
	VkPipeline p;
	VkResult r = vkCreateGraphicsPipelines(d, 0, 1, &gci, 0, &p);
	printf("pipeline%s: %d\n", library ? " library" : "", r);
	return library ? r == VK_SUCCESS : r != VK_SUCCESS;
}
