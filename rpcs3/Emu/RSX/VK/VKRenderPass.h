#pragma once

#include "VulkanAPI.h"
#include "Utilities/geometry.h"

#include <span>

namespace vk
{
	class image;
	class command_buffer;

	u64 get_renderpass_key(std::span<const vk::image* const> images, std::span<const u8> input_attachment_ids = {});
	u64 get_renderpass_key(std::span<const vk::image* const> images, u64 previous_key, std::span<const u8> input_attachment_ids = {});
	u64 get_renderpass_key(VkFormat surface_format, u8 color_attachment_count = 1, u8 sample_count = 1);
	u64 get_renderpass_key(VkFormat color_format, VkFormat depth_format, u8 color_attachment_count = 1, u8 sample_count = 1);
	u64 get_renderpass_key_no_attachments(u8 sample_count);
	VkRenderPass get_renderpass(VkDevice dev, u64 renderpass_key);

	bool renderpass_has_input_attachments(u64 renderpass_key);
	bool renderpass_has_no_attachments(u64 renderpass_key);

	// Decode part of the renderpass key and return only format information bits
	u64 get_renderpass_format_key(u64 renderpass_key);

	void clear_renderpass_cache(VkDevice dev);

	// Renderpass scope management helpers.
	// NOTE: These are not thread safe by design.
	void begin_renderpass(VkDevice dev, const vk::command_buffer& cmd, u64 renderpass_key, VkFramebuffer target, const coordu& framebuffer_region);
	void begin_renderpass(const vk::command_buffer& cmd, VkRenderPass pass, VkFramebuffer target, const coordu& framebuffer_region);
	void end_renderpass(const vk::command_buffer& cmd);
	bool is_renderpass_open(const vk::command_buffer& cmd);

	using renderpass_op_callback_t = std::function<void(const vk::command_buffer&, VkRenderPass, VkFramebuffer)>;
	void renderpass_op(const vk::command_buffer& cmd, const renderpass_op_callback_t& op);
}
