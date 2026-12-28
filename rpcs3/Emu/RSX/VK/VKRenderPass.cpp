#include "stdafx.h"

#include "Utilities/mutex.h"
#include "VKRenderPass.h"
#include "vkutils/image.h"

#include "Emu/RSX/Common/unordered_map.hpp"

namespace vk
{
	struct active_renderpass_info_t
	{
		VkRenderPass pass = VK_NULL_HANDLE;
		VkFramebuffer fbo = VK_NULL_HANDLE;
	};

	atomic_t<u64> g_cached_renderpass_key = 0;
	VkRenderPass  g_cached_renderpass = VK_NULL_HANDLE;
	rsx::unordered_map<VkCommandBuffer, active_renderpass_info_t>  g_current_renderpass;

	shared_mutex g_renderpass_cache_mutex;
	rsx::unordered_map<u64, VkRenderPass> g_renderpass_cache;

	// Key structure
	// 0-7 color_format
	// 8-15 depth_format
	// 16-21 sample_counts
	// 22-36 current layouts
	// 37-41 input attachments
	// 42-49 input attachment source index. slot ^ input index, identity encodes as 0
	// 50-59 reserved
	// 60-63 flags. Allocated from bit 63 downwards.
	// NOTE: Keys are persisted in the pipeline cache. Existing fields must not move.
	union renderpass_key_blob
	{
	private:
		enum RpImageLayout : u64
		{
			RP_IMAGE_LAYOUT_UNDEFINED = 0,
			RP_IMAGE_LAYOUT_GENERAL = 1,
			RP_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2,
			RP_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3,
			RP_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL = 4,
			RP_IMAGE_LAYOUT_UNUSED = 5,
		};

		// Low bit of each 3-bit field in layout_blob
		static constexpr u64 layout_field_lsb_mask = 0b001'001'001'001'001;

		// Internal utils
		static u64 encode_layout(VkImageLayout layout)
		{
			switch (+layout)
			{
			case VK_IMAGE_LAYOUT_GENERAL:
			case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
				return static_cast<u64>(layout);
			case VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT:
				return static_cast<u64>(RP_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL);
			default:
				fmt::throw_exception("Unsupported layout 0x%llx here", static_cast<usz>(layout));
			}
		}

		static VkImageLayout decode_layout(u64 encoded)
		{
			switch (encoded)
			{
			case RP_IMAGE_LAYOUT_GENERAL:
			case RP_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			case RP_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
				return static_cast<VkImageLayout>(encoded);
			case RP_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL:
				return VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
			case RP_IMAGE_LAYOUT_UNUSED:
				return VK_IMAGE_LAYOUT_UNDEFINED;
			default:
				fmt::throw_exception("Unsupported layout encoding 0x%llx here", encoded);
			}
		}

	public:
		// Flags relative to the flags field
		enum : u64
		{
			flag_no_attachments = (1ull << 3), // Bit 63. Renderpass has no attachments
		};

		u64 encoded;

		struct
		{
			u64 color_format                : 8;
			u64 depth_format                : 8;
			u64 sample_count                : 6;
			u64 layout_blob                 : 15;
			u64 input_attachments_mask      : 5;  // Enable/disable state
			u64 input_attachments_lookup    : 8;  // Redirection table
			u64 reserved                    : 10;
			u64 flags                       : 4;
		};

		renderpass_key_blob(u64 encoded_) : encoded(encoded_)
		{}

		// Encoders
		inline void set_layout(u32 index, VkImageLayout layout)
		{
			switch (+layout)
			{
			case VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT:
			case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_GENERAL:
				layout_blob |= encode_layout(layout) << (index * 3);
				break;
			default:
				fmt::throw_exception("Unsupported image layout 0x%x", static_cast<u32>(layout));
			}
		}

		inline void set_unused(u32 index)
		{
			layout_blob |= static_cast<u64>(RP_IMAGE_LAYOUT_UNUSED) << (index * 3);
		}

		inline void set_input_attachment(u32 index, u32 source)
		{
			ensure(index < 4 && source < 4);
			input_attachments_mask |= (1ull << index);
			input_attachments_lookup |= static_cast<u64>(source ^ index) << (index * 2);
		}

		inline void set_format(VkFormat format)
		{
			switch (format)
			{
			case VK_FORMAT_D16_UNORM:
			case VK_FORMAT_D32_SFLOAT:
			case VK_FORMAT_D24_UNORM_S8_UINT:
			case VK_FORMAT_D32_SFLOAT_S8_UINT:
				depth_format = static_cast<u64>(format);
				break;
			default:
				color_format = static_cast<u64>(format);
				break;
			}
		}

		// Decoders
		inline VkSampleCountFlagBits get_sample_count() const
		{
			return static_cast<VkSampleCountFlagBits>(sample_count);
		}

		inline VkFormat get_color_format() const
		{
			return static_cast<VkFormat>(color_format);
		}

		inline VkFormat get_depth_format() const
		{
			return static_cast<VkFormat>(depth_format);
		}

		std::vector<VkAttachmentReference> get_input_attachments() const
		{
			if (input_attachments_mask == 0) [[likely]]
			{
				return {};
			}

			const auto layouts = get_image_layouts();
			std::vector<VkAttachmentReference> result;

			for (u32 i = 0; i < 4; ++i)
			{
				if (!(input_attachments_mask & (1ull << i)))
				{
					continue;
				}

				if (!input_attachments_lookup) [[ likely ]]
				{
					result.push_back({ i, layouts[i] });
					continue;
				}

				const u32 source_id = i ^ ((input_attachments_lookup >> (i * 2)) & 0x3);
				ensure(layouts[source_id] != VK_IMAGE_LAYOUT_UNDEFINED);

				// Sparse slots are skipped in the attachment reference
				const u64 blanks_below = get_blank_layouts() & ((1ull << (source_id * 3)) - 1);
				const u32 attachment_index = source_id - static_cast<u32>(std::popcount(blanks_below & layout_field_lsb_mask));
				result.push_back({ attachment_index, layouts[source_id] });
			}

			return result;
		}

		std::vector<VkImageLayout> get_image_layouts() const
		{
			std::vector<VkImageLayout> result;

			for (u32 i = 0, layout_offset = 0; i < 5; ++i, layout_offset += 3)
			{
				if (const auto layout_encoding = (layout_blob >> layout_offset) & 0x7)
				{
					result.push_back(decode_layout(layout_encoding));
				}
				else
				{
					break;
				}
			}

			return result;
		}

		inline bool has_no_attachments() const
		{
			return !!(flags & flag_no_attachments);
		}

		inline u64 get_blank_layouts() const
		{
			// Bit-twiddling to encode all blank slots with RP_IMAGE_LAYOUT_UNUSED
			const u64 blob = layout_blob;
			const u64 blanks = blob & ~(blob >> 1) & (blob >> 2) & layout_field_lsb_mask;
			return blanks * RP_IMAGE_LAYOUT_UNUSED;
		}
	};

	static_assert(sizeof(renderpass_key_blob) == sizeof(u64));

	u64 get_renderpass_key(std::span<const vk::image* const> images, std::span<const u8> input_attachment_sources)
	{
		// Use get_renderpass_key_no_attachments for passes without attachments
		ensure(!images.empty());

		renderpass_key_blob key(0);

		for (u32 i = 0; i < ::size32(images); ++i)
		{
			const auto& surface = images[i];
			if (!surface)
			{
				key.set_unused(i);
				continue;
			}

			key.set_format(surface->format());
			key.set_layout(i, surface->current_layout);
			key.sample_count = surface->samples();
		}

		for (u32 i = 0; i < ::size32(input_attachment_sources); ++i)
		{
			key.set_input_attachment(i, input_attachment_sources[i]);
		}

		return key.encoded;
	}

	u64 get_renderpass_key(std::span<const vk::image* const> images, u64 previous_key, std::span<const u8> input_attachment_sources)
	{
		// Partial update; assumes compatible renderpass keys
		renderpass_key_blob key(previous_key);
		key.layout_blob = 0;
		key.input_attachments_mask = 0;
		key.input_attachments_lookup = 0;

		for (u32 i = 0; i < ::size32(images); ++i)
		{
			if (!images[i])
			{
				key.set_unused(i);
				continue;
			}

			key.set_layout(i, images[i]->current_layout);
		}

		for (u32 i = 0; i < ::size32(input_attachment_sources); ++i)
		{
			key.set_input_attachment(i, input_attachment_sources[i]);
		}

		return key.encoded;
	}

	u64 get_renderpass_key(VkFormat surface_format, u8 color_attachment_count, u8 sample_count)
	{
		renderpass_key_blob key(0);
		key.sample_count = sample_count;

		switch (surface_format)
		{
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_D32_SFLOAT:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			key.depth_format = static_cast<u64>(surface_format);
			key.layout_blob = static_cast<u64>(VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
			break;
		default:
			key.color_format = static_cast<u64>(surface_format);
			for (u8 i = 0; i < color_attachment_count; ++i)
			{
				key.set_layout(i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
			}
			break;
		}

		return key.encoded;
	}

	u64 get_renderpass_key(VkFormat color_format, VkFormat depth_format, u8 color_attachment_count, u8 sample_count)
	{
		renderpass_key_blob key(0);
		key.sample_count = sample_count;

		u32 image_index = 0;
		if (color_format != VK_FORMAT_UNDEFINED)
		{
			key.set_format(color_format);
			for (u8 i = 0; i < color_attachment_count; ++i)
			{
				key.set_layout(image_index++, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
			}
		}

		if (depth_format != VK_FORMAT_UNDEFINED)
		{
			key.set_format(depth_format);
			key.set_layout(image_index++, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
		}

		return key.encoded;
	}

	u64 get_renderpass_key_no_attachments(u8 sample_count)
	{
		renderpass_key_blob key(0);
		key.sample_count = sample_count;
		key.flags = renderpass_key_blob::flag_no_attachments;
		return key.encoded;
	}

	VkRenderPass get_renderpass(VkDevice dev, u64 renderpass_key)
	{
		// 99.999% of checks will go through this block once on-disk shader cache has loaded
		{
			reader_lock lock(g_renderpass_cache_mutex);

			auto found = g_renderpass_cache.find(renderpass_key);
			if (found != g_renderpass_cache.end())
			{
				return found->second;
			}
		}

		std::lock_guard lock(g_renderpass_cache_mutex);

		// Check again
		auto found = g_renderpass_cache.find(renderpass_key);
		if (found != g_renderpass_cache.end())
		{
			return found->second;
		}

		// Decode
		renderpass_key_blob key(renderpass_key);
		VkSampleCountFlagBits samples = static_cast<VkSampleCountFlagBits>(key.sample_count);
		std::vector<VkImageLayout> rtv_layouts;
		VkImageLayout dsv_layout = VK_IMAGE_LAYOUT_UNDEFINED;

		VkFormat color_format = static_cast<VkFormat>(key.color_format);
		VkFormat depth_format = static_cast<VkFormat>(key.depth_format);

		if (key.has_no_attachments())
		{
			// Raster-only pass. Only the sample count is meaningful, the rest decodes to an empty subpass.
			ensure(!color_format && !depth_format && !key.layout_blob && !key.input_attachments_mask);
		}

		std::vector<VkAttachmentDescription> attachments = {};
		std::vector<VkAttachmentReference> attachment_references;

		rtv_layouts = key.get_image_layouts();
		if (depth_format)
		{
			dsv_layout = rtv_layouts.back();
			rtv_layouts.pop_back();
		}

		u32 attachment_count = 0;
		for (const auto &layout : rtv_layouts)
		{
			if (layout == VK_IMAGE_LAYOUT_UNDEFINED)
			{
				// Blank slot
				attachment_references.push_back({ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED });
				continue;
			}

			VkAttachmentDescription color_attachment_description = {};
			color_attachment_description.format = color_format;
			color_attachment_description.samples = samples;
			color_attachment_description.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			color_attachment_description.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			color_attachment_description.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			color_attachment_description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			color_attachment_description.initialLayout = layout;
			color_attachment_description.finalLayout = layout;

			attachments.push_back(std::move(color_attachment_description));
			attachment_references.push_back({ attachment_count++, layout });
		}

		if (depth_format)
		{
			VkAttachmentDescription depth_attachment_description = {};
			depth_attachment_description.format = depth_format;
			depth_attachment_description.samples = samples;
			depth_attachment_description.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			depth_attachment_description.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			depth_attachment_description.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			depth_attachment_description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
			depth_attachment_description.initialLayout = dsv_layout;
			depth_attachment_description.finalLayout = dsv_layout;
			attachments.push_back(std::move(depth_attachment_description));

			attachment_references.push_back({ attachment_count, dsv_layout });
		}

		VkSubpassDescription subpass = {};
		subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		subpass.colorAttachmentCount = ::size32(rtv_layouts);
		subpass.pColorAttachments = rtv_layouts.empty() ? nullptr : attachment_references.data();
		subpass.pDepthStencilAttachment = depth_format? &attachment_references.back() : nullptr;

		rsx::simple_array<VkSubpassDependency> subpass_dependencies;
		const auto input_attachments = key.get_input_attachments();
		if (!input_attachments.empty())
		{
			subpass.inputAttachmentCount = ::size32(input_attachments);
			subpass.pInputAttachments = input_attachments.data();

			subpass_dependencies.push_back({
				.srcSubpass = 0,
				.dstSubpass = 0,
				.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
				.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT
			});
		}

		VkRenderPassCreateInfo rp_info = {};
		rp_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
		rp_info.attachmentCount = ::size32(attachments);
		rp_info.pAttachments = attachments.data();
		rp_info.subpassCount = 1;
		rp_info.pSubpasses = &subpass;
		rp_info.dependencyCount = subpass_dependencies.size();
		rp_info.pDependencies = subpass_dependencies.data();

		VkRenderPass result;
		CHECK_RESULT(vkCreateRenderPass(dev, &rp_info, NULL, &result));

		g_renderpass_cache[renderpass_key] = result;
		return result;
	}

	bool renderpass_has_input_attachments(u64 renderpass_key)
	{
		renderpass_key_blob key(renderpass_key);
		return key.input_attachments_mask != 0u;
	}

	bool renderpass_has_no_attachments(u64 renderpass_key)
	{
		renderpass_key_blob key(renderpass_key);
		return key.has_no_attachments();
	}

	u64 get_renderpass_format_key(u64 renderpass_key)
	{
		renderpass_key_blob key(renderpass_key);
		key.layout_blob = key.get_blank_layouts();
		key.input_attachments_mask = 0;
		key.input_attachments_lookup = 0;
		return key.encoded;
	}

	void clear_renderpass_cache(VkDevice dev)
	{
		// Wipe current status
		g_cached_renderpass_key = 0;
		g_cached_renderpass = VK_NULL_HANDLE;
		g_current_renderpass.clear();

		// Destroy cache
		for (const auto &renderpass : g_renderpass_cache)
		{
			vkDestroyRenderPass(dev, renderpass.second, nullptr);
		}

		g_renderpass_cache.clear();
	}

	void begin_renderpass(const vk::command_buffer& cmd, VkRenderPass pass, VkFramebuffer target, const coordu& framebuffer_region)
	{
		auto& renderpass_info = g_current_renderpass[cmd];
		if (renderpass_info.pass == pass && renderpass_info.fbo == target)
		{
			return;
		}
		else if (renderpass_info.pass != VK_NULL_HANDLE)
		{
			end_renderpass(cmd);
		}

		VkRenderPassBeginInfo rp_begin = {};
		rp_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		rp_begin.renderPass = pass;
		rp_begin.framebuffer = target;
		rp_begin.renderArea.offset.x = static_cast<s32>(framebuffer_region.x);
		rp_begin.renderArea.offset.y = static_cast<s32>(framebuffer_region.y);
		rp_begin.renderArea.extent.width = framebuffer_region.width;
		rp_begin.renderArea.extent.height = framebuffer_region.height;

		vkCmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
		renderpass_info = { pass, target };
	}

	void begin_renderpass(VkDevice dev, const vk::command_buffer& cmd, u64 renderpass_key, VkFramebuffer target, const coordu& framebuffer_region)
	{
		if (renderpass_key != g_cached_renderpass_key)
		{
			g_cached_renderpass = get_renderpass(dev, renderpass_key);
			g_cached_renderpass_key = renderpass_key;
		}

		begin_renderpass(cmd, g_cached_renderpass, target, framebuffer_region);
	}

	void end_renderpass(const vk::command_buffer& cmd)
	{
		vkCmdEndRenderPass(cmd);
		g_current_renderpass[cmd] = {};
	}

	bool is_renderpass_open(const vk::command_buffer& cmd)
	{
		return g_current_renderpass[cmd].pass != VK_NULL_HANDLE;
	}

	void renderpass_op(const vk::command_buffer& cmd, const renderpass_op_callback_t& op)
	{
		const auto& active = g_current_renderpass[cmd];
		op(cmd, active.pass, active.fbo);
	}
}
